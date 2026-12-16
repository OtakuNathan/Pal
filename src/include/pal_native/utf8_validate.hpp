#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <string>
#include <optional>

namespace pal::native_v1::utf8 {
inline bool continuation_byte(char byte) noexcept {
    return (static_cast<unsigned char>(byte) & 0xc0) == 0x80;
}
inline std::size_t prefix_end(std::string_view text, std::size_t end) noexcept {
    if (end > text.size())
        end = text.size();
    while (end && end < text.size() && continuation_byte(text[end]))
        --end;
    return end;
}
inline std::size_t suffix_begin(std::string_view text, std::size_t begin) noexcept {
    while (begin < text.size() && continuation_byte(text[begin]))
        ++begin;
    return begin;
}

inline bool valid_utf8(std::string_view text) noexcept {
    for (std::size_t i = 0; i < text.size();) {
        auto first = static_cast<unsigned char>(text[i++]);
        if (first < 0x80)
            continue;
        unsigned count;
        std::uint32_t value;
        if (first >= 0xc2 && first <= 0xdf) {
            count = 1;
            value = first & 0x1f;
        } else if (first >= 0xe0 && first <= 0xef) {
            count = 2;
            value = first & 0x0f;
        } else if (first >= 0xf0 && first <= 0xf4) {
            count = 3;
            value = first & 0x07;
        } else
            return false;
        if (count > text.size() - i)
            return false;
        for (unsigned n = 0; n < count; ++n) {
            auto next = static_cast<unsigned char>(text[i++]);
            if ((next & 0xc0) != 0x80)
                return false;
            value = (value << 6) | (next & 0x3f);
        }
        if ((count == 2 && value < 0x800) || (count == 3 && value < 0x10000) ||
            (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff)
            return false;
    }
    return true;
}
// The code-point projection uses the same validated UTF-8 contract. No
// replacement character or ambiguous normalization is permitted.
inline std::optional<std::u32string> points(std::string_view text) {
    if (!valid_utf8(text))
        return {};
    std::u32string result;
    result.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        auto first = static_cast<unsigned char>(text[i++]);
        if (first < 0x80) {
            result.push_back(first);
            continue;
        }
        unsigned count = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        std::uint32_t value = first & (count == 1 ? 0x1f : count == 2 ? 0x0f : 0x07);
        for (unsigned n = 0; n < count; ++n)
            value = (value << 6) | (static_cast<unsigned char>(text[i++]) & 0x3f);
        result.push_back(static_cast<char32_t>(value));
    }
    return result;
}
}
