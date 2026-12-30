#pragma once
#include "canonical_json_digest.hpp"

namespace pal::native_v1::model::role_model_identity {
inline constexpr unsigned contract_version = 1;
using canonical_json_digest::Code;
using canonical_json_digest::Digest;
using canonical_json_digest::Writer;
struct FingerprintInput {
    Digest value;
};
inline Digest fingerprint(FingerprintInput input) {
    if (input.value.code != Code::ok)
        return {input.value.code};
    if (input.value.digest.size() != 64)
        return {Code::invalid};
    return std::move(input.value);
}
struct ConfigurationInput {
    Digest value;
};
inline Digest configuration(ConfigurationInput input) {
    return fingerprint({std::move(input.value)});
}
inline constexpr unsigned configuration_version = 1;
struct ScopeInput {
    bool valid = true;
    std::u32string run, attempt;
};
inline Digest scope(ScopeInput input) {
    if (!input.valid)
        return {Code::invalid};
    Writer writer;
    if (!writer.append("[") || !writer.ascii_string(input.run) || !writer.append(",") ||
        !writer.ascii_string(input.attempt) || !writer.append("]"))
        return {writer.valid() ? Code::invalid : Code::crypto};
    auto result = writer.finish();
    if (result.code == Code::ok)
        result.digest.insert(0, "bunshin:");
    return result;
}
}
