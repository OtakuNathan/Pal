#pragma once
#include "pal_native/utf8_whitespace.hpp"
#include <algorithm>
#include <string_view>

namespace pal::native_v1::channel {
// PhysicalRegistration accepts one immutable menu across all endpoints.
// Input is already admitted UTF-8. Empty descriptions are absent from the projection.
inline constexpr std::size_t command_menu_capacity = 100;
inline bool menu_description_present(std::string_view description) noexcept {
    return utf8::first_nonspace(description) < description.size();
}
inline bool valid_menu_entry(std::string_view name, std::string_view description) noexcept {
    if (name.empty() || name.size() > 32 ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != name.npos)
        return false;
    auto [start, size] = utf8::trim_extent(description);
    return size && std::ranges::count_if(description.substr(start, size),
                                         [](unsigned char c) { return (c & 0xc0) != 0x80; }) <= 256;
}
}
