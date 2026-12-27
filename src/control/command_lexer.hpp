#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::control {
// Grammar only: no command registry, provider metadata, or model invocation.
struct CommandLexeme {
    bool present = false;
    std::string name;
    std::vector<std::string> arguments;
    std::string raw;
};

inline std::string trim(std::string_view value) {
    auto [start, length] = utf8::trim_extent(value);
    return std::string(value.substr(start, length));
}

inline std::string name_token(std::string_view input) {
    auto value = trim(input);
    if (value.starts_with('/'))
        value.erase(0, 1);
    if (auto at = value.find('@'); at != std::string::npos)
        value.resize(at);
    for (auto pos = value.begin(); pos != value.end(); ++pos)
        if (*pos >= 'A' && *pos <= 'Z')
            *pos = static_cast<char>(*pos + ('a' - 'A'));
    return value;
}

// Called only by the authenticated channel ingress adapter, not by the
// model or execution tool router. A structured slash indication remains a
// control candidate; registry resolution decides whether it is known.
inline bool slash_candidate(std::string_view text, bool explicit_slash) noexcept {
    if (explicit_slash)
        return true;
    auto start = utf8::first_nonspace(text);
    return start < text.size() && text[start] == '/';
}

inline bool shell_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Equivalent to POSIX shlex with comments disabled: adjacent quoted and
// unquoted segments form one token; only quote/backslash escape in double
// quotes. Unclosed quotes and terminal escapes are a typed lexical refusal.
// The legacy text protocol then uses Unicode whitespace splitting, explicitly.
inline std::optional<std::vector<std::string>> quoted_words(std::string_view input) {
    std::vector<std::string> words;
    for (std::size_t pos = 0; pos < input.size();) {
        while (pos < input.size() && shell_space(input[pos]))
            ++pos;
        if (pos == input.size())
            break;
        std::string word;
        while (pos < input.size() && !shell_space(input[pos])) {
            auto c = input[pos++];
            if (c == '\\') {
                if (pos == input.size())
                    return std::nullopt;
                word += input[pos++];
            } else if (c == '\'' || c == '"') {
                const auto quote = c;
                while (pos < input.size() && input[pos] != quote) {
                    auto part = input[pos++];
                    if (quote == '"' && part == '\\') {
                        if (pos == input.size())
                            return std::nullopt;
                        part = input[pos++];
                        if (part != '"' && part != '\\')
                            word += '\\';
                    }
                    word += part;
                }
                if (pos == input.size())
                    return std::nullopt;
                ++pos;
            } else
                word += c;
        }
        words.push_back(transfer::move(word));
    }
    return words;
}

inline std::vector<std::string> whitespace_words(std::string_view input) {
    std::vector<std::string> result;
    std::size_t start = 0;
    for (std::size_t pos = 0; pos < input.size();) {
        auto boundary = pos;
        if (utf8::consume_whitespace(input, &pos)) {
            if (start < boundary)
                result.emplace_back(input.substr(start, boundary - start));
            start = pos;
        }
    }
    if (start < input.size())
        result.emplace_back(input.substr(start));
    return result;
}

inline CommandLexeme lex_command(std::string_view raw) {
    auto text = trim(raw);
    if (text.empty())
        return {};
    std::string_view body = text;
    if (body.starts_with('/'))
        body.remove_prefix(1);
    auto quoted = quoted_words(body);
    auto words = quoted ? transfer::move(quoted).value() : whitespace_words(body);
    if (words.empty())
        return {};
    CommandLexeme result{true, name_token(words.front()), {}, transfer::move(text)};
    result.arguments.reserve(words.size() - 1);
    for (std::size_t i = 1; i < words.size(); ++i) {
        auto word = trim(words[i]);
        if (!word.empty())
            result.arguments.push_back(transfer::move(word));
    }
    return result;
}

struct ExplicitCommand {
    std::string name;
    std::vector<std::string> arguments;
    std::string raw;
};

inline CommandLexeme explicit_command(ExplicitCommand input) {
    CommandLexeme result{true, name_token(input.name), {}, trim(input.raw)};
    result.arguments.reserve(input.arguments.size());
    for (auto argument = input.arguments.begin(); argument != input.arguments.end(); ++argument) {
        auto word = trim(*argument);
        if (!word.empty())
            result.arguments.push_back(transfer::move(word));
    }
    return result;
}
}
