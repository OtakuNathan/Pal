#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace pal::native_v1::utf8 {
// All callers supply admitted UTF-8. Advance to the next scalar boundary.
inline std::uint32_t consume_scalar(std::string_view value, std::size_t* pos) noexcept {
    auto cp = static_cast<std::uint32_t>(static_cast<unsigned char>(value[(*pos)++]));
    unsigned continuation = cp < 0x80 ? 0 : cp < 0xe0 ? 1 : cp < 0xf0 ? 2 : 3;
    if (continuation)
        cp &= (1u << (6 - continuation)) - 1;
    for (unsigned n = 0; n < continuation && *pos < value.size(); ++n)
        cp = (cp << 6) | (static_cast<unsigned char>(value[(*pos)++]) & 0x3f);
    return cp;
}
inline bool consume_whitespace(std::string_view value, std::size_t* pos) noexcept {
    auto cp = consume_scalar(value, pos);
    return (cp >= 9 && cp <= 13) || (cp >= 0x1c && cp <= 0x20) || cp == 0x85 || cp == 0xa0 ||
           cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200a) || cp == 0x2028 || cp == 0x2029 ||
           cp == 0x202f || cp == 0x205f || cp == 0x3000;
}
inline std::size_t first_nonspace(std::string_view value) noexcept {
    for (std::size_t pos = 0; pos < value.size();) {
        auto start = pos;
        if (!consume_whitespace(value, &pos))
            return start;
    }
    return value.size();
}
inline std::pair<std::size_t, std::size_t> trim_extent(std::string_view value) noexcept {
    auto start = first_nonspace(value);
    if (start == value.size())
        return {0, 0};
    std::size_t end = start;
    for (auto pos = start; pos < value.size();) {
        if (!consume_whitespace(value, &pos))
            end = pos;
    }
    return {start, end - start};
}
}
