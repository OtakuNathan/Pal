#pragma once
#include "route_origin.hpp"
#include <optional>
#include <vector>

namespace pal::native_v1::model::role_endpoint_admission {
inline constexpr unsigned contract_version = 1;
enum class Code {
    ok,
    invalid_contract,
    missing_endpoint,
    ambiguous_alias,
    not_allowed,
    active_stale,
    unavailable,
    shape_stale,
    fingerprint_stale,
    origin_failed
};
struct Verdict {
    Code code = Code::ok;
};
struct AliasRow {
    std::string identity, binding;
    std::vector<std::optional<std::u32string>> origin;
};
struct Selection {
    bool valid = true;
    std::string requested, preferred, active;
    bool available = false;
    std::vector<AliasRow> catalogue;
};
struct Proof {
    bool valid = true;
    std::string requested_shape, expected_shape, requested_fingerprint, expected_fingerprint;
};

inline bool digest_format(std::string_view value) noexcept {
    if (value.size() != 64)
        return false;
    for (auto ch : value)
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return false;
    return true;
}

inline Verdict select(Selection value) {
    if (!value.valid)
        return {Code::invalid_contract};
    if (value.requested.empty())
        return {Code::missing_endpoint};
    if (!value.preferred.empty() && value.preferred != value.requested) {
        // A current identity always takes precedence over a former spelling,
        // including a disabled current endpoint.
        for (auto const& row : value.catalogue)
            if (row.identity == value.preferred)
                return {Code::not_allowed};
        std::optional<std::size_t> match;
        for (std::size_t i = 0; i < value.catalogue.size(); ++i) {
            auto& row = value.catalogue[i];
            if (row.identity.empty())
                return {Code::invalid_contract};
            if (row.binding.empty())
                continue;
            if (!digest_format(row.binding))
                return {Code::invalid_contract};
            auto expected = route_origin::compile({true, std::move(row.origin)});
            if (expected.code != canonical_json_digest::Code::ok)
                return {Code::origin_failed};
            if (expected.digest != row.binding)
                continue;
            if (match)
                return {Code::ambiguous_alias};
            match = i;
        }
        if (!match || value.catalogue[*match].identity != value.requested)
            return {Code::not_allowed};
    }
    if (value.preferred.empty() && !value.active.empty() && value.active != value.requested)
        return {Code::active_stale};
    if (!value.available)
        return {Code::unavailable};
    return {};
}
inline Verdict verify(Proof value) noexcept {
    if (!value.valid || value.expected_shape.empty() || !digest_format(value.expected_fingerprint))
        return {Code::invalid_contract};
    if (value.requested_shape != value.expected_shape)
        return {Code::shape_stale};
    if (value.requested_fingerprint != value.expected_fingerprint)
        return {Code::fingerprint_stale};
    return {};
}
}
