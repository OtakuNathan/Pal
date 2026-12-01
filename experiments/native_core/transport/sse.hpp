#pragma once
#include "pal_native/http.hpp"
#include <charconv>
#include <stdexcept>
#include <string_view>

namespace pal::native_v1::http::detail {

// Incremental SSE parser. Feed one byte at a time so a single network chunk
// can contain arbitrarily many events without building an event queue.
// EOF does not dispatch a partial event. CR, LF, CRLF and an initial BOM work
// across chunk boundaries. The event bound applies to accumulated data.
class SseParser {
public:
    explicit SseParser(std::size_t max) : limit_(max) {}
    std::optional<SseEvent> push(char c) {
        if (after_cr_) {
            after_cr_ = false;
            if (c == '\n') return {};
        }
        if (c == '\r' || c == '\n') {
            after_cr_ = c == '\r';
            return finish_line();
        }
        if (line_.size() >= limit_) throw std::length_error("SSE line limit");
        line_.push_back(c);
        return {};
    }
private:
    std::size_t limit_;
    bool after_cr_ = false, first_line_ = true, has_data_ = false;
    std::string line_, event_, id_, data_;
    std::optional<std::uint64_t> retry_;

    static bool utf8(std::string_view s) noexcept {
        for(std::size_t i=0;i<s.size();) {
            unsigned char c=static_cast<unsigned char>(s[i++]);
            if(c<0x80) continue;
            unsigned count;
            std::uint32_t cp;
            if(c>=0xc2 && c<=0xdf) { count=1; cp=c&31; }
            else if(c>=0xe0 && c<=0xef) { count=2; cp=c&15; }
            else if(c>=0xf0 && c<=0xf4) { count=3; cp=c&7; }
            else return false;
            if(count>s.size()-i) return false;
            for(unsigned j=0;j<count;++j) {
                auto next=static_cast<unsigned char>(s[i++]);
                if((next&0xc0)!=0x80) return false;
                cp=(cp<<6)|(next&63);
            }
            if((count==2 && cp<0x800) || (count==3 && cp<0x10000) ||
               (cp>=0xd800 && cp<=0xdfff) || cp>0x10ffff) return false;
        }
        return true;
    }
    std::optional<SseEvent> finish_line() {
        std::string_view line(line_);
        if (first_line_) {
            first_line_ = false;
            if (line.starts_with("\xef\xbb\xbf")) line.remove_prefix(3);
        }
        if(!utf8(line)) throw std::invalid_argument("invalid SSE UTF-8");
        std::optional<SseEvent> result;
        if (line.empty()) {
            if (has_data_) {
                data_.pop_back(); // remove the one appended line separator
                result.emplace(SseEvent{event_.empty() ? "message" : std::move(event_),
                                        id_, std::move(data_), retry_});
            }
            event_.clear();
            data_.clear();
            has_data_ = false;
            retry_.reset();
        } else if (line.front() != ':') {
            auto colon = line.find(':');
            auto field = line.substr(0, colon);
            auto value = colon == line.npos ? std::string_view{} : line.substr(colon + 1);
            if (value.starts_with(' ')) value.remove_prefix(1);
            if (field == "data") {
                if (data_.size() >= limit_ || value.size() >= limit_ - data_.size())
                    throw std::length_error("SSE event limit");
                data_.append(value);
                data_.push_back('\n');
                has_data_ = true;
            } else if (field == "event") {
                event_.assign(value);
            } else if (field == "id" && value.find('\0') == value.npos) {
                id_.assign(value);
            } else if (field == "retry" && !value.empty()) {
                std::uint64_t n{};
                auto rc = std::from_chars(value.data(), value.data() + value.size(), n);
                if (rc.ec == std::errc{} && rc.ptr == value.data() + value.size()) retry_ = n;
            }
        }
        line_.clear();
        return result;
    }
};

} // namespace pal::native_v1::http::detail
