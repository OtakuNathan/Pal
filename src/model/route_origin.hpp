#pragma once
#include <utility>
#include "canonical_json_digest.hpp"
#include <optional>
#include <vector>

namespace pal::native_v1::model::route_origin {
inline constexpr unsigned contract_version = 1;
struct Input {
    bool valid = true;
    std::vector<std::optional<std::u32string>> fields;
};
// The historic origin used by the portable alias resolver is a six- or
// seven-member ASCII JSON list, with comma-space separators.
inline canonical_json_digest::Digest compile(Input input) {
    auto fields = std::exchange(input.fields, {});
    using D = canonical_json_digest::Code;
    if (!input.valid || (fields.size() != 6 && fields.size() != 7))
        return {D::invalid};
    for (std::size_t i = 0; i < fields.size(); ++i)
        if (i != 5 && !fields[i])
            return {D::invalid};
    while (fields[2]->ends_with(U'/'))
        fields[2]->pop_back();
    canonical_json_digest::Writer writer;
    if (!writer.append("["))
        return {D::crypto};
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (i && !writer.append(", "))
            return {D::crypto};
        if (fields[i] ? !writer.ascii_string(*fields[i]) : !writer.append("null"))
            return {writer.valid() ? D::invalid : D::crypto};
    }
    if (!writer.append("]"))
        return {D::crypto};
    return writer.finish();
}

}
