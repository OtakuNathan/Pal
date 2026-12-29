#pragma once
#include <cstddef>
#include <string_view>

namespace pal::native_v1::persistence::archive_json {
// Shared structural grammar for authenticated and daily archive bytes.
// A number's lexical representation remains opaque, even for integers
// outside machine range and historical Python nonfinite constants.
struct Cursor {
    std::string_view value;
    std::size_t offset{};

    void space() noexcept {
        while (offset < value.size() && (value[offset] == ' ' || value[offset] == '\n' ||
                                         value[offset] == '\r' || value[offset] == '\t'))
            ++offset;
    }
    bool string_end() noexcept {
        if (offset == value.size() || value[offset++] != '"')
            return false;
        while (offset < value.size()) {
            auto ch = static_cast<unsigned char>(value[offset++]);
            if (ch == '"')
                return true;
            if (ch < 0x20)
                return false;
            if (ch != '\\')
                continue;
            if (offset == value.size())
                return false;
            auto escaped = value[offset++];
            if (escaped == 'u') {
                for (unsigned n = 0; n < 4; ++n) {
                    if (offset == value.size())
                        return false;
                    auto hex = value[offset++];
                    if (!((hex >= '0' && hex <= '9') || (hex >= 'a' && hex <= 'f') ||
                          (hex >= 'A' && hex <= 'F')))
                        return false;
                }
            } else if (std::string_view(R"("\/bfnrt)").find(escaped) == std::string_view::npos)
                return false;
        }
        return false;
    }
    bool literal(std::string_view token) noexcept {
        if (!value.substr(offset).starts_with(token))
            return false;
        offset += token.size();
        return true;
    }
    bool number_end() noexcept {
        auto digit = [this]() {
            return offset < value.size() && value[offset] >= '0' && value[offset] <= '9';
        };
        if (offset < value.size() && value[offset] == '-')
            ++offset;
        if (!digit())
            return false;
        if (value[offset] == '0')
            ++offset;
        else
            while (digit())
                ++offset;
        if (offset < value.size() && value[offset] == '.') {
            ++offset;
            if (!digit())
                return false;
            while (digit())
                ++offset;
        }
        if (offset < value.size() && (value[offset] == 'e' || value[offset] == 'E')) {
            ++offset;
            if (offset < value.size() && (value[offset] == '+' || value[offset] == '-'))
                ++offset;
            if (!digit())
                return false;
            while (digit())
                ++offset;
        }
        return true;
    }
    bool value_end() noexcept {
        return value_end(0);
    }
    bool value_end(unsigned depth) noexcept {
        if (offset == value.size() || depth > 1024)
            return false;
        auto ch = value[offset];
        if (ch == '"')
            return string_end();
        if (ch == '{' || ch == '[') {
            ++offset;
            const char close = ch == '{' ? '}' : ']';
            space();
            if (offset < value.size() && value[offset] == close) {
                ++offset;
                return true;
            }
            for (;;) {
                if (ch == '{') {
                    if (!string_end())
                        return false;
                    space();
                    if (offset == value.size() || value[offset++] != ':')
                        return false;
                    space();
                }
                if (!value_end(depth + 1))
                    return false;
                space();
                if (offset == value.size())
                    return false;
                if (value[offset] == close) {
                    ++offset;
                    return true;
                }
                if (value[offset++] != ',')
                    return false;
                space();
            }
        }
        if (ch == 't')
            return literal("true");
        if (ch == 'f')
            return literal("false");
        if (ch == 'n')
            return literal("null");
        if (ch == 'N')
            return literal("NaN");
        if (ch == 'I')
            return literal("Infinity");
        if (ch == '-' && value.substr(offset).starts_with("-Infinity"))
            return literal("-Infinity");
        return number_end();
    }
};
}
