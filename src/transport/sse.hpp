#pragma once
#include "pal_native/http.hpp"
#include "curl_common.hpp"
#include <charconv>
#include <cstdio>
#define SM_DEF "sse_line_phase.inc"
#include "jacquard/machine.hpp"
#include <string_view>

namespace pal::native_v1::http::detail {

// Incremental SSE parser. Feed one byte at a time so a single network chunk
// can contain arbitrarily many events without building an event queue.
// EOF does not dispatch a partial event. CR, LF, CRLF and an initial BOM work
// across chunk boundaries. The event bound applies to accumulated data.
enum class SseCode { ok, limit, protocol };
struct SseResult {
    SseCode code = SseCode::ok;
    std::optional<SseEvent> event{};
};
struct SseMachine final : jacquard::SseLinePhase::Machine<SseMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, SseMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(SseMachine::validate_rulebook());
class SseParser {
  public:
    explicit SseParser(std::size_t max) : limit_(max) {}
    SseResult push(char c) noexcept {
        if (phase_.state() == SseMachine::State::Failed)
            return {failure_};
        if (phase_.state() == SseMachine::State::AfterCR) {
            if (!phase_.dispatch<SseMachine::Event::Resume>())
                invariant();
            if (c == '\n')
                return {};
        }
        if (c == '\r' || c == '\n') {
            bool accepted = c == '\r' ? phase_.dispatch<SseMachine::Event::CR>()
                                      : phase_.dispatch<SseMachine::Event::LF>();
            if (!accepted)
                invariant();
            return finish_line();
        }
        if (line_.size() >= limit_)
            return fail(SseCode::limit);
        line_.push_back(c);
        return {};
    }

  private:
    std::size_t limit_;
    SseMachine phase_;
    SseCode failure_ = SseCode::ok;
    bool first_line_ = true, has_data_ = false;
    std::string line_, event_, id_, data_;
    std::optional<std::uint64_t> retry_;

    [[noreturn]] static void invariant() noexcept {
        std::fputs("native SSE line relation violated\n", stderr);
        std::terminate();
    }
    SseResult fail(SseCode code) noexcept {
        if (!phase_.dispatch<SseMachine::Event::Fault>())
            invariant();
        failure_ = code;
        return {code};
    }
    SseResult finish_line() noexcept {
        std::string_view line(line_);
        if (first_line_) {
            first_line_ = false;
            if (line.starts_with("\xef\xbb\xbf"))
                line.remove_prefix(3);
        }
        if (!transport_detail::utf8(line))
            return fail(SseCode::protocol);
        std::optional<SseEvent> result;
        if (line.empty()) {
            if (has_data_) {
                data_.pop_back(); // remove the one appended line separator
                result.emplace(SseEvent{event_.empty() ? "message" : std::move(event_), id_,
                                        std::move(data_), retry_});
            }
            event_.clear();
            data_.clear();
            has_data_ = false;
            retry_.reset();
        } else if (line.front() != ':') {
            auto colon = line.find(':');
            auto field = line.substr(0, colon);
            auto value = colon == line.npos ? std::string_view{} : line.substr(colon + 1);
            if (value.starts_with(' '))
                value.remove_prefix(1);
            if (field == "data") {
                if (data_.size() >= limit_ || value.size() >= limit_ - data_.size())
                    return fail(SseCode::limit);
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
                if (rc.ec == std::errc{} && rc.ptr == value.data() + value.size())
                    retry_ = n;
            }
        }
        line_.clear();
        return {SseCode::ok, std::move(result)};
    }
};

} // namespace pal::native_v1::http::detail
