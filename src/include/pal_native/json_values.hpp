#pragma once
#include "pal_native/prompt_ir.hpp"
#include "pal_native/utf8_validate.hpp"
#include <cmath>
namespace pal::native_v1::ir {
// JSON_NOEXCEPTION must not turn malformed native producer values into aborts
// or replacement characters. Validate the exact wire value before serialization.
using ::pal::native_v1::utf8::valid_utf8;
inline Status validate_wire_json(Json const* value, std::size_t depth) {
    if (depth >= 128)
        return Error{ErrorKind::limit, "wire JSON depth limit"};
    if (value->is_string()) {
        if (!valid_utf8(*value->get_ptr<std::string const*>()))
            return Error{ErrorKind::schema, "invalid wire UTF-8"};
    } else if (value->is_number_float()) {
        if (!std::isfinite(value->get<double>()))
            return Error{ErrorKind::schema, "nonfinite wire number"};
    } else if (value->is_object()) {
        for (auto it = value->begin(); it != value->end(); ++it) {
            if (!valid_utf8(it.key()))
                return Error{ErrorKind::schema, "invalid wire UTF-8 key"};
            if (auto error = validate_wire_json(&*it, depth + 1))
                return error;
        }
    } else if (value->is_array()) {
        for (auto child = (*value).cbegin(); child != (*value).cend(); ++child)
            if (auto error = validate_wire_json(&*child, depth + 1))
                return error;
    } else if (value->is_binary() || value->is_discarded())
        return Error{ErrorKind::schema, "unsupported wire JSON value"};
    return {};
}
inline Status validate_wire_json(Json const* value) {
    return validate_wire_json(value, 0);
}
}
