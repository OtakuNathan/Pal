#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "exact_magnitude.hpp"

namespace pal::native_v1::model::role_request_admission {
inline constexpr unsigned contract_version = 1;
enum class Code {
    ok,
    invalid_contract,
    unknown_field,
    identity_type,
    run,
    attempt,
    request_id,
    operation,
    operation_options,
    counter,
    compact,
    compact_capacity,
    model,
    output_budget,
    successor,
    timeout
};
enum class Operation { generate, preflight, count, compact, compact_transaction };
struct Envelope {
    bool valid = true;
    std::vector<std::u32string> fields;
    bool identity_types = false;
    std::u32string run, attempt, claimed_run, claimed_attempt;
};
struct OptionsInput {
    bool valid = true;
    std::u32string request_id, operation;
    bool stream = false, compact_source = false, types = false;
    std::optional<std::uint64_t> target;
};
struct Options {
    Code code = Code::ok;
    Operation operation = Operation::generate;
    bool stream = false, compact_source = false;
    std::uint32_t target = 0;
};
struct Auxiliary {
    bool valid = true;
    Operation operation = Operation::generate;
    bool compact_source = false, count_supported = false, compact_supported = false;
    std::uint32_t target = 0;
    std::optional<std::uint64_t> context;
};
struct Body {
    bool valid = true;
    std::optional<std::u32string> model_hint;
    std::u32string model;
    std::string requested, ceiling;
};

inline Code envelope(Envelope value) noexcept {
    if (!value.valid)
        return Code::invalid_contract;
    constexpr std::u32string_view allowed[] = {U"run_id",
                                               U"_broker_attempt_id",
                                               U"request_id",
                                               U"endpoint_id",
                                               U"endpoint_spec_fingerprint",
                                               U"wire_shape",
                                               U"operation",
                                               U"stream",
                                               U"timeout_seconds",
                                               U"request",
                                               U"compact_source",
                                               U"compact_target",
                                               U"successor"};
    for (auto const& key : value.fields)
        if (std::find(std::begin(allowed), std::end(allowed), key) == std::end(allowed))
            return Code::unknown_field;
    if (!value.identity_types)
        return Code::identity_type;
    if (value.run.empty() || value.attempt.empty() || value.run != value.claimed_run)
        return Code::run;
    if (value.attempt != value.claimed_attempt)
        return Code::attempt;
    return Code::ok;
}
inline bool valid_request_id(std::u32string_view value) noexcept {
    if (value.empty() || value.size() > 128)
        return false;
    for (auto c : value)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-'))
            return false;
    return true;
}
inline Options options(OptionsInput value) noexcept {
    if (!value.valid)
        return {Code::invalid_contract};
    if (!valid_request_id(value.request_id))
        return {Code::request_id};
    Operation op;
    if (value.operation == U"generate")
        op = Operation::generate;
    else if (value.operation == U"preflight")
        op = Operation::preflight;
    else if (value.operation == U"input_tokens")
        op = Operation::count;
    else if (value.operation == U"compact")
        op = Operation::compact;
    else if (value.operation == U"compact_transaction")
        op = Operation::compact_transaction;
    else
        return {Code::operation};
    if (!value.types || !value.target || *value.target > UINT32_MAX ||
        (op != Operation::generate && value.stream) ||
        (op != Operation::count && value.compact_source) ||
        (op != Operation::compact && *value.target != 0) ||
        (op == Operation::compact && *value.target == 0))
        return {Code::operation_options};
    return {Code::ok, op, value.stream, value.compact_source,
            static_cast<std::uint32_t>(*value.target)};
}
inline Code auxiliary(Auxiliary value) noexcept {
    if (!value.valid)
        return Code::invalid_contract;
    if (value.operation == Operation::count && !value.count_supported)
        return Code::counter;
    if ((value.operation == Operation::compact ||
         value.operation == Operation::compact_transaction || value.compact_source) &&
        !value.compact_supported)
        return Code::compact;
    if (value.target && value.context && value.target > *value.context)
        return Code::compact_capacity;
    return Code::ok;
}
inline Code body(Body value) noexcept {
    if (!value.valid || value.model.empty() || value.requested.empty() ||
        !exact_magnitude::valid(value.requested) || !exact_magnitude::valid(value.ceiling))
        return Code::invalid_contract;
    if (value.model_hint && *value.model_hint != value.model)
        return Code::model;
    if (!value.ceiling.empty() && exact_magnitude::less(value.ceiling, value.requested))
        return Code::output_budget;
    return Code::ok;
}
inline Code successor(unsigned operation) noexcept {
    if (operation > static_cast<unsigned>(Operation::compact_transaction))
        return Code::invalid_contract;
    return static_cast<Operation>(operation) == Operation::compact_transaction ? Code::ok
                                                                               : Code::successor;
}
struct TimeoutInput {
    bool valid = true;
    double value = 0.;
};
inline Code timeout(TimeoutInput input) noexcept {
    if (!input.valid)
        return Code::invalid_contract;
    return std::isfinite(input.value) && input.value > 0. && input.value <= 3900. ? Code::ok
                                                                                  : Code::timeout;
}
}
