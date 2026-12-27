#pragma once
#include "../../../include/pal_native/transfer.hpp"
#include "dsml.hpp"

namespace pal::native_v1::model::deepseek {
// Incremental lexical gate. The stream lifecycle remains the shape's
// Jacquard machine. This owns only incomplete lexemes and Markdown context;
// it never grants tool execution or accepts a semantic terminal.
class BodyGate {
    std::string pending_, line_;
    char fence_ = 0;
    std::size_t fence_size_ = 0, ticks_ = 0;
    bool hidden_ = false;

    bool boundary() const noexcept {
        if (fence_ || ticks_ || !strip(line_).empty())
            return false;
        std::size_t count = 0;
        for (auto at = std::size_t{0}; at < line_.size(); at += space_size(line_, at))
            ++count;
        return count <= 3;
    }
    void complete_line() {
        auto line = std::string_view(line_);
        std::size_t at = 0;
        while (at < line.size() && line[at] == ' ' && at < 4)
            ++at;
        char marker = at < line.size() ? line[at] : 0;
        auto end = at;
        if (marker == '`' || marker == '~')
            while (end < line.size() && line[end] == marker)
                ++end;
        if (at <= 3 && end - at >= 3) {
            if (!fence_ && !ticks_) {
                fence_ = marker;
                fence_size_ = end - at;
            } else if (fence_ == marker && end - at >= fence_size_ &&
                       strip(line.substr(end)).empty()) {
                fence_ = 0;
                fence_size_ = 0;
            }
        } else if (!fence_) {
            for (at = 0; at < line.size();) {
                if (line[at] != '`') {
                    ++at;
                    continue;
                }
                end = at + 1;
                while (end < line.size() && line[end] == '`')
                    ++end;
                // The portable regex excludes the escaped first backtick only.
                auto count = end - at - (at && line[at - 1] == '\\');
                if (count) {
                    if (!ticks_)
                        ticks_ = count;
                    else if (ticks_ == count)
                        ticks_ = 0;
                }
                at = end;
            }
        }
        line_.clear();
    }
    void observe(std::string_view text) {
        for (std::size_t at = 0; at < text.size();) {
            auto newline = text.find('\n', at);
            if (newline == std::string_view::npos) {
                line_.append(text.substr(at));
                break;
            }
            line_.append(text.substr(at, newline - at + 1));
            complete_line();
            at = newline + 1;
        }
    }
    static bool possible(std::string_view text) {
        std::string normalized;
        // Bounded in grammar length rather than scanning arbitrary long text.
        for (std::size_t at = 0; at < text.size();) {
            if (auto width = space_size(text, at))
                at += width;
            else if (auto width = bar(text, at)) {
                normalized += '|';
                at += width;
            } else
                normalized += lower(text[at++]);
            if (normalized.size() > 20)
                return false;
        }
        for (auto token : {"<|dsml|tool_calls", "<||dsml|tool_calls", "<|dsml||tool_calls",
                           "<||dsml||tool_calls"})
            if (std::string_view(token).starts_with(normalized))
                return !normalized.empty();
        return false;
    }

  public:
    bool hidden() const noexcept {
        return hidden_;
    }
    std::string feed(std::string value, bool final = false) {
        if (hidden_)
            return {};
        pending_ += value;
        std::string released;
        std::size_t at = 0;
        while (at < pending_.size()) {
            auto next = pending_.find('<', at);
            if (next == std::string::npos)
                next = pending_.size();
            auto plain = std::string_view(pending_).substr(at, next - at);
            released.append(plain);
            observe(plain);
            at = next;
            if (at == pending_.size())
                break;
            if (boundary()) {
                auto tag = tag_at(pending_, at);
                if (tag && !tag->close && tag->kind == TagKind::calls) {
                    hidden_ = true;
                    at = pending_.size();
                    break;
                }
                if (possible(std::string_view(pending_).substr(at))) {
                    if (final) {
                        hidden_ = true;
                        at = pending_.size();
                    }
                    break;
                }
            }
            released += '<';
            observe("<");
            ++at;
        }
        pending_.erase(0, at);
        return released;
    }
};
struct Envelope {
    std::string prefix;
    std::vector<Invocation> calls;
};
inline ir::Result<Envelope> parse_envelope(std::string text, bool preserve_native) {
    BodyGate gate;
    auto prefix = gate.feed(text, true);
    if (!gate.hidden())
        return grammar_error("DeepSeek missing tool envelope");
    auto encoded = canonicalize(text.substr(prefix.size()));
    std::string_view body(encoded);
    if (!body.starts_with(calls_open))
        return grammar_error("DeepSeek malformed tool envelope");
    body.remove_prefix(calls_open.size());
    auto close = body.find(calls_close);
    if (close == std::string_view::npos)
        return grammar_error("DeepSeek unclosed tool envelope");
    auto suffix = strip(body.substr(close + calls_close.size()));
    if (!suffix.empty() && suffix != "<｜end▁of▁sentence｜>")
        return grammar_error("DeepSeek content after tool envelope");
    if (!preserve_native && body.find(calls_open) != std::string_view::npos)
        return grammar_error("DeepSeek nested tool envelope");
    if (preserve_native)
        return Envelope{transfer::move(prefix), {}};
    auto calls = invokes(body.substr(0, close));
    if (std::holds_alternative<ir::Error>(calls))
        return std::get<ir::Error>(calls);
    if (std::get<0>(calls).empty())
        return grammar_error("DeepSeek empty tool envelope");
    return Envelope{transfer::move(prefix), std::get<0>(transfer::move(calls))};
}
struct BodyPrefix {
    std::string reasoning, text;
};
inline ir::Result<BodyPrefix> split_prefix(std::string prefix, bool thinking, bool structured) {
    auto close = prefix.find("</think>");
    if (close != std::string::npos) {
        auto reasoning = std::string_view(prefix).substr(0, close);
        if (reasoning.starts_with("<think>"))
            reasoning.remove_prefix(7);
        auto text = std::string_view(prefix).substr(close + 8);
        if (text.find("<think>") != std::string_view::npos ||
            text.find("</think>") != std::string_view::npos)
            return grammar_error("DeepSeek malformed thinking delimiters");
        return BodyPrefix{std::string(strip(reasoning)), std::string(strip(text))};
    }
    if (prefix.find("<think>") != std::string::npos)
        return grammar_error("DeepSeek unclosed thinking block");
    if (thinking && !structured && !strip(prefix).empty())
        return grammar_error("DeepSeek missing thinking boundary");
    return BodyPrefix{"", std::string(strip(prefix))};
}
}
