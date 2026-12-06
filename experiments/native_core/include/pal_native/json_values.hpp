#pragma once
#include "pal_native/prompt_ir.hpp"
#include <cmath>
namespace pal::native_v1::ir {
// JSON_NOEXCEPTION must not turn malformed native producer values into aborts
// or replacement characters. Validate the exact wire value before serialization.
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
inline Status validate_wire_json(Json const& value, std::size_t depth = 0) {
    if (depth >= 128)
        return Error{ErrorKind::limit, "wire JSON depth limit"};
    if (value.is_string()) {
        if (!valid_utf8(value.get_ref<std::string const&>()))
            return Error{ErrorKind::schema, "invalid wire UTF-8"};
    } else if (value.is_number_float()) {
        if (!std::isfinite(value.get<double>()))
            return Error{ErrorKind::schema, "nonfinite wire number"};
    } else if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!valid_utf8(it.key()))
                return Error{ErrorKind::schema, "invalid wire UTF-8 key"};
            if (auto error = validate_wire_json(*it, depth + 1))
                return error;
        }
    } else if (value.is_array()) {
        for (auto const& child : value)
            if (auto error = validate_wire_json(child, depth + 1))
                return error;
    } else if (value.is_binary() || value.is_discarded())
        return Error{ErrorKind::schema, "unsupported wire JSON value"};
    return {};
}
}
