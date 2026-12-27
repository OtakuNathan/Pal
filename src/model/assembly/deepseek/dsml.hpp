#pragma once
#include "../../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <array>
#include <string_view>

namespace pal::native_v1::model::deepseek {
// A pure lexical/grammar operation. All views are local to an owned string;
// no provider bytes, parser cursors or mutable state escape the operation.
inline ir::Error grammar_error(std::string_view diagnostic) noexcept {
    return {ir::ErrorKind::schema, diagnostic};
}

// Python's str.isspace repertoire, encoded in UTF-8. Tags themselves are
// ASCII apart from the two accepted bar encodings.
inline std::size_t space_size(std::string_view source, std::size_t at) noexcept {
    if (at >= source.size())
        return 0;
    auto c = static_cast<unsigned char>(source[at]);
    if (c == 0x20 || (c >= 9 && c <= 13) || (c >= 28 && c <= 31))
        return 1;
    auto tail = source.substr(at);
    for (auto spelling : {"\u0085", "\u00a0", "\u1680", "\u2000", "\u2001", "\u2002", "\u2003",
                          "\u2004", "\u2005", "\u2006", "\u2007", "\u2008", "\u2009", "\u200a",
                          "\u2028", "\u2029", "\u202f", "\u205f", "\u3000"})
        if (tail.starts_with(spelling))
            return std::string_view(spelling).size();
    return 0;
}
inline std::size_t skip_space(std::string_view source, std::size_t at) noexcept {
    while (auto width = space_size(source, at))
        at += width;
    return at;
}
inline std::string_view strip(std::string_view source) noexcept {
    auto begin = skip_space(source, 0);
    auto end = begin;
    for (auto at = begin; at < source.size();) {
        if (auto width = space_size(source, at))
            at += width;
        else {
            ++at;
            end = at;
        }
    }
    return source.substr(begin, end - begin);
}
constexpr char lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}
inline bool matches_ascii(std::string_view source, std::size_t at,
                          std::string_view token) noexcept {
    return at <= source.size() && token.size() <= source.size() - at &&
           std::equal(token.begin(), token.end(), source.begin() + at,
                      [](char a, char b) { return a == lower(b); });
}
inline bool word_byte(char c) noexcept {
    auto v = static_cast<unsigned char>(lower(c));
    return (v >= 'a' && v <= 'z') || (v >= '0' && v <= '9') || v == '_' || v >= 128;
}
enum class TagKind : std::uint8_t { calls, invoke, parameter };
struct Tag {
    TagKind kind;
    bool close;
    std::size_t end;
};
inline std::size_t bar(std::string_view source, std::size_t at) noexcept {
    if (at >= source.size())
        return 0;
    if (source[at] == '|')
        return 1;
    return source.substr(at).starts_with("｜") ? std::string_view("｜").size() : 0;
}
inline std::optional<Tag> tag_at(std::string_view source, std::size_t at) noexcept {
    if (at >= source.size() || source[at] != '<')
        return {};
    at = skip_space(source, at + 1);
    bool close = at < source.size() && source[at] == '/';
    if (close)
        at = skip_space(source, at + 1);
    auto width = bar(source, at);
    if (!width)
        return {};
    at += width;
    at += bar(source, at);
    at = skip_space(source, at);
    if (!matches_ascii(source, at, "dsml"))
        return {};
    at = skip_space(source, at + 4);
    width = bar(source, at);
    if (!width)
        return {};
    at += width;
    at += bar(source, at);
    at = skip_space(source, at);
    constexpr std::array names{std::pair{std::string_view("tool_calls"), TagKind::calls},
                               std::pair{std::string_view("invoke"), TagKind::invoke},
                               std::pair{std::string_view("parameter"), TagKind::parameter}};
    for (auto item : names)
        if (matches_ascii(source, at, item.first)) {
            auto end = at + item.first.size();
            if (end == source.size() || space_size(source, end) || !word_byte(source[end]))
                return Tag{item.second, close, end};
        }
    return {};
}
inline std::string_view tag_name(TagKind kind) noexcept {
    switch (kind) {
    case TagKind::calls:
        return "tool_calls";
    case TagKind::invoke:
        return "invoke";
    case TagKind::parameter:
        return "parameter";
    }
    std::terminate();
}
inline std::string canonicalize(std::string source) {
    std::string out;
    out.reserve(source.size());
    std::size_t at = 0;
    while (at < source.size()) {
        auto next = source.find('<', at);
        if (next == std::string::npos) {
            out.append(source, at);
            break;
        }
        out.append(source, at, next - at);
        if (auto tag = tag_at(source, next)) {
            out += tag->close ? "</｜DSML｜" : "<｜DSML｜";
            out += tag_name(tag->kind);
            at = tag->end;
        } else {
            out += '<';
            at = next + 1;
        }
    }
    return out;
}
inline constexpr std::string_view calls_open = "<｜DSML｜tool_calls>",
                                  calls_close = "</｜DSML｜tool_calls>";
inline constexpr std::string_view invoke_open = "<｜DSML｜invoke",
                                  invoke_close = "</｜DSML｜invoke>";
inline constexpr std::string_view param_open = "<｜DSML｜parameter",
                                  param_close = "</｜DSML｜parameter>";

class Cursor {
    std::string_view body_;
    std::size_t at_ = 0;

  public:
    explicit Cursor(std::string_view body) noexcept : body_(body) {}
    bool consume(std::string_view token) noexcept {
        if (!body_.substr(at_).starts_with(token))
            return false;
        at_ += token.size();
        return true;
    }
    bool whitespace() noexcept {
        auto before = at_;
        at_ = skip_space(body_, at_);
        return before != at_;
    }
    bool done() const noexcept {
        return at_ == body_.size();
    }
    std::optional<std::string_view> through(std::string_view token) noexcept {
        auto end = body_.find(token, at_);
        if (end == std::string_view::npos)
            return {};
        auto text = body_.substr(at_, end - at_);
        at_ = end + token.size();
        return text;
    }
    std::optional<std::string> named() {
        if (!whitespace() || !consume("name=\""))
            return {};
        auto name = through("\"");
        if (!name || strip(*name).empty())
            return {};
        return std::string(strip(*name));
    }
};
inline ir::Result<ir::Json> parameters(std::string_view body) {
    Cursor cursor(body);
    ir::Json args = ir::Json::object();
    cursor.whitespace();
    while (!cursor.done()) {
        if (!cursor.consume(param_open))
            return grammar_error("DeepSeek malformed parameter content");
        auto name = cursor.named();
        if (!name || !cursor.whitespace() || !cursor.consume("string=\""))
            return grammar_error("DeepSeek malformed parameter attributes");
        bool string_value = cursor.consume("true\">");
        if (!string_value && !cursor.consume("false\">"))
            return grammar_error("DeepSeek malformed parameter string flag");
        auto raw = cursor.through(param_close);
        if (!raw || args.contains(*name))
            return grammar_error("DeepSeek repeated or unclosed parameter");
        if (string_value)
            wire_json::put(&args, *name, std::string(*raw));
        else {
            auto parsed = ir::parse_json(*raw);
            if (std::holds_alternative<ir::Json>(parsed))
                wire_json::put(&args, *name, std::get<ir::Json>(transfer::move(parsed)));
            else
                return grammar_error("DeepSeek parameter is not valid JSON");
        }
        cursor.whitespace();
    }
    return args;
}
struct Invocation {
    std::string name;
    ir::Json arguments;
};
inline ir::Result<std::vector<Invocation>> invokes(std::string_view body) {
    Cursor cursor(body);
    std::vector<Invocation> calls;
    cursor.whitespace();
    while (!cursor.done()) {
        if (!cursor.consume(invoke_open))
            return grammar_error("DeepSeek malformed invoke content");
        auto name = cursor.named();
        if (!name || !cursor.consume(">"))
            return grammar_error("DeepSeek malformed invoke attributes");
        auto content = cursor.through(invoke_close);
        if (!content)
            return grammar_error("DeepSeek unclosed invoke");
        auto args = parameters(*content);
        if (std::holds_alternative<ir::Error>(args))
            return std::get<ir::Error>(args);
        calls.push_back({*transfer::move(name), std::get<0>(transfer::move(args))});
        cursor.whitespace();
    }
    return calls;
}
// Called only for native tool-input fields, never arbitrary body text.
inline ir::Result<ir::Json> normalize_input(std::string name, ir::Json input) {
    if (input.is_object())
        return input;
    if (!input.is_string())
        return grammar_error("DeepSeek invalid tool input");
    auto raw = input.get<std::string>();
    auto parsed = ir::parse_json(raw.empty() ? "{}" : raw);
    if (auto* value = std::get_if<ir::Json>(&parsed); value && value->is_object())
        return std::get<ir::Json>(transfer::move(parsed));
    auto canonical = canonicalize(std::string(strip(raw)));
    std::string_view text(canonical);
    if (text.starts_with(param_open))
        return parameters(text);
    if (text.starts_with(calls_open)) {
        if (!text.ends_with(calls_close))
            return grammar_error("DeepSeek native input envelope not closed");
        text.remove_prefix(calls_open.size());
        text.remove_suffix(calls_close.size());
    } else if (!text.starts_with(invoke_open))
        return grammar_error("DeepSeek tool input is not object or DSML");
    auto decoded = invokes(text);
    if (std::holds_alternative<ir::Error>(decoded))
        return std::get<ir::Error>(decoded);
    auto calls = std::get<0>(transfer::move(decoded));
    if (calls.size() != 1 || calls[0].name != name)
        return grammar_error("DeepSeek native input name mismatch");
    return std::exchange(calls[0].arguments, {});
}
}
