#pragma once
#include "values.hpp"

namespace pal::native_v1::persistence::archive_json {
// Shared structural grammar for authenticated and daily archive bytes.
// A number's lexical representation remains opaque, even for integers
// outside machine range and historical Python nonfinite constants.
inline void space(std::string_view value, std::size_t& i) noexcept {
    while (i < value.size() &&
           (value[i] == ' ' || value[i] == '\n' || value[i] == '\r' || value[i] == '\t'))
        ++i;
}
inline bool string_end(std::string_view value, std::size_t& i) noexcept {
    if (i == value.size() || value[i++] != '"')
        return false;
    while (i < value.size()) {
        auto ch = static_cast<unsigned char>(value[i++]);
        if (ch == '"')
            return true;
        if (ch < 0x20)
            return false;
        if (ch != '\\')
            continue;
        if (i == value.size())
            return false;
        auto escaped = value[i++];
        if (escaped == 'u') {
            for (unsigned n = 0; n < 4; ++n) {
                if (i == value.size())
                    return false;
                auto hex = value[i++];
                if (!((hex >= '0' && hex <= '9') || (hex >= 'a' && hex <= 'f') ||
                      (hex >= 'A' && hex <= 'F')))
                    return false;
            }
        } else if (std::string_view(R"("\/bfnrt)").find(escaped) == std::string_view::npos)
            return false;
    }
    return false;
}
inline bool literal(std::string_view value, std::size_t& i, std::string_view token) noexcept {
    if (!value.substr(i).starts_with(token))
        return false;
    i += token.size();
    return true;
}
inline bool number_end(std::string_view value, std::size_t& i) noexcept {
    auto digit = [&]() { return i < value.size() && value[i] >= '0' && value[i] <= '9'; };
    if (i < value.size() && value[i] == '-')
        ++i;
    if (!digit())
        return false;
    if (value[i] == '0')
        ++i;
    else
        while (digit())
            ++i;
    if (i < value.size() && value[i] == '.') {
        ++i;
        if (!digit())
            return false;
        while (digit())
            ++i;
    }
    if (i < value.size() && (value[i] == 'e' || value[i] == 'E')) {
        ++i;
        if (i < value.size() && (value[i] == '+' || value[i] == '-'))
            ++i;
        if (!digit())
            return false;
        while (digit())
            ++i;
    }
    return true;
}
inline bool value_end(std::string_view value, std::size_t& i, unsigned depth = 0) noexcept {
    if (i == value.size() || depth > 1024)
        return false;
    auto ch = value[i];
    if (ch == '"')
        return string_end(value, i);
    if (ch == '{' || ch == '[') {
        ++i;
        const char close = ch == '{' ? '}' : ']';
        space(value, i);
        if (i < value.size() && value[i] == close) {
            ++i;
            return true;
        }
        for (;;) {
            if (ch == '{') {
                if (!string_end(value, i))
                    return false;
                space(value, i);
                if (i == value.size() || value[i++] != ':')
                    return false;
                space(value, i);
            }
            if (!value_end(value, i, depth + 1))
                return false;
            space(value, i);
            if (i == value.size())
                return false;
            if (value[i] == close) {
                ++i;
                return true;
            }
            if (value[i++] != ',')
                return false;
            space(value, i);
        }
    }
    if (ch == 't')
        return literal(value, i, "true");
    if (ch == 'f')
        return literal(value, i, "false");
    if (ch == 'n')
        return literal(value, i, "null");
    if (ch == 'N')
        return literal(value, i, "NaN");
    if (ch == 'I')
        return literal(value, i, "Infinity");
    if (ch == '-' && value.substr(i).starts_with("-Infinity"))
        return literal(value, i, "-Infinity");
    return number_end(value, i);
}
}
