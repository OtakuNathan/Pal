#pragma once
#include <string_view>

namespace pal::native_v1::memory {
inline bool valid_provider_id(std::string_view id) noexcept {
    auto first = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_';
    };
    if (id.empty() || !first(id.front()))
        return false;
    for (auto c : id)
        if (!first(c) && c != '-' && c != '.')
            return false;
    return true;
}

}
