#pragma once
#include <string_view>

namespace pal::native_v1::model::exact_magnitude {
// Empty denotes an absent value; present values are positive canonical hex.
inline bool valid(std::string_view value) noexcept {
    if (value.empty())
        return true;
    if (value.front() == '0')
        return false;
    for (auto digit : value)
        if (!((digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f')))
            return false;
    return true;
}
inline bool less(std::string_view a, std::string_view b) noexcept {
    return a.size() < b.size() || (a.size() == b.size() && a < b);
}
}
