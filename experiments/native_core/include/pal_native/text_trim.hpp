#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace pal::native_v1::text {
inline std::size_t space_width(std::string_view text) noexcept {
    if (text.empty())
        return 0;
    auto first = static_cast<unsigned char>(text.front());
    if ((first >= 0x09 && first <= 0x0d) || (first >= 0x1c && first <= 0x20))
        return 1;
    if (text.starts_with("\xc2\x85") || text.starts_with("\xc2\xa0"))
        return 2;
    if (text.size() < 3)
        return 0;
    auto second = static_cast<unsigned char>(text[1]), third = static_cast<unsigned char>(text[2]);
    return (first == 0xe1 && second == 0x9a && third == 0x80) ||
                   (first == 0xe2 && second == 0x80 &&
                    ((third >= 0x80 && third <= 0x8a) || third == 0xa8 || third == 0xa9 ||
                     third == 0xaf)) ||
                   (first == 0xe2 && second == 0x81 && third == 0x9f) ||
                   (first == 0xe3 && second == 0x80 && third == 0x80)
               ? 3
               : 0;
}
inline std::string strip(std::string value) {
    std::string_view remaining = value;
    while (auto width = space_width(remaining))
        remaining.remove_prefix(width);
    auto first = value.size() - remaining.size();
    std::size_t last = first;
    for (std::size_t pos = first; pos < value.size();) {
        if (auto width = space_width(std::string_view(value).substr(pos))) {
            pos += width;
        } else {
            // Scan a non-whitespace UTF-8 byte without interpreting its contents.
            last = ++pos;
        }
    }
    return value.substr(first, last - first);
}
}
