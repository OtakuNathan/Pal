#pragma once
#include "canonical_json_digest.hpp"

namespace pal::native_v1::model::role_replay_proof {
inline constexpr unsigned contract_version = 1;
using canonical_json_digest::Code;
using canonical_json_digest::Writer;
using Receipt = canonical_json_digest::Digest;
struct Input {
    Code code = Code::invalid;
    bool compact{};
    std::string digest;
};
inline Input input(Receipt value, bool compact) {
    return {value.code, compact, std::move(value.digest)};
}
inline Receipt compile(Input value) {
    if (value.code != Code::ok)
        return {value.code};
    if (value.digest.size() != 64)
        return {Code::invalid};
    if (value.compact)
        value.digest.insert(0, "compact:");
    return {Code::ok, std::move(value.digest)};
}
}
