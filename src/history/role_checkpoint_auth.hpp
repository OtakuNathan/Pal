#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../persistence/runtime_key.hpp"
#include "../security/fernet.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/text_trim.hpp"
#include <array>
#include <charconv>
#include <chrono>
#include <optional>

namespace pal::native_v1::history::role_checkpoint_auth {
namespace p = persistence;
namespace fern = security::fernet;
inline constexpr std::string_view purpose = "pal_bunshin_logical_coroutine_checkpoint_v8";
inline constexpr unsigned contract_version = 6;
enum class Code {
    ok,
    invalid_version,
    invalid_envelope,
    authentication,
    identity_mismatch,
    invalid_private,
    missing_coroutine,
    missing_snapshot,
    invalid_snapshot,
    snapshot_identity_mismatch,
    invalid_metric,
    encryption
};
struct Receipt {
    Code code = Code::invalid_envelope;
    std::string plaintext{}, field{};
    int system{}; // Native diagnostic only; the existing Portal receipt is unchanged.
};
struct SealReceipt {
    Code code = Code::invalid_private;
    std::string envelope{}, field{};
    int system{};
};
struct KeyFailure {
    int system = 0;
};
using KeyOutcome = std::variant<fern::Key, KeyFailure>;
inline KeyOutcome checkpoint_key(std::string root) {
    // Verification is strictly read-only. A missing key cannot be repaired
    // by manufacturing a replacement during authentication.
    auto master =
        p::runtime_key::resolve(transfer::move(root), p::runtime_key::Policy::require_existing);
    if (!master.failure.ok() || !master.key)
        return KeyFailure{master.failure.system};
    auto derived = master.key->derive(p::prefix(purpose));
    if (!derived.failure.ok())
        return KeyFailure{derived.failure.system};
    auto key = fern::Key::from_bytes(fern::Bytes(derived.value.begin(), derived.value.end()));
    OPENSSL_cleanse(derived.value.data(), derived.value.size());
    if (auto* fault = std::get_if<fern::Failure>(&key))
        return KeyFailure{static_cast<int>(*fault)};
    return std::get<fern::Key>(transfer::move(key));
}
inline constexpr std::array identity_names{
    "logical_coroutine_id",   "workflow_id",      "stage_key", "sequence",
    "producer_fencing_token", "runtime_spec_hash"};
// Lexical value lookup is a local non-escaping implementation borrow.
inline std::optional<std::string_view> field(ir::JsonObjectMembers const* members,
                                             std::string_view name) {
    for (auto raw = (*members).cbegin(); raw != (*members).cend(); ++raw)
        if (raw->key == name)
            return raw->value;
    return {};
}
inline std::optional<std::string> as_string(std::optional<std::string_view> raw) {
    if (!raw)
        return {};
    auto parsed = ir::parse_json(*raw);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_string())
        return {};
    auto text = value->get<std::string>();
    if (text.find('\0') != text.npos)
        return {};
    return text;
}
inline std::optional<std::uint64_t> unsigned_identity(std::optional<std::string_view> raw,
                                                      bool allow_zero) {
    if (!raw || raw->empty())
        return {};
    std::uint64_t value = 0;
    auto result = std::from_chars(raw->data(), raw->data() + raw->size(), value);
    if (result.ec != std::errc{} || result.ptr != raw->data() + raw->size() ||
        (!allow_zero && !value))
        return {};
    return value;
}
inline bool object(std::optional<std::string_view> raw) {
    // The enclosing strict scanner already verified nested grammar and
    // duplicate keys; do not materialize opaque snapshot/metrics values.
    return raw && !raw->empty() && raw->front() == '{';
}
// Each strict-split fragment is an owning plaintext copy. Cleanse all
// copied values, including nested snapshot modules on rejected receipts.
struct FragmentCleanup {
    ir::JsonObjectMembers fields;
    explicit FragmentCleanup(ir::JsonObjectMembers input) noexcept
        : fields(transfer::move(input)) {}
    FragmentCleanup(FragmentCleanup const&) = delete;
    FragmentCleanup& operator=(FragmentCleanup const&) = delete;
    ~FragmentCleanup() {
        for (auto item = fields.begin(); item != fields.end(); ++item) {
            if (!item->value.empty())
                OPENSSL_cleanse(item->value.data(), item->value.size());
            if (!item->key.empty())
                OPENSSL_cleanse(item->key.data(), item->key.size());
        }
    }
};
inline std::optional<Receipt> validate_snapshot(std::string_view snapshot,
                                                std::array<std::string, 6> const* expected) {
    auto parsed = ir::split_json_object_strict(snapshot);
    if (!std::holds_alternative<ir::JsonObjectMembers>(parsed))
        return Receipt{Code::invalid_snapshot};
    FragmentCleanup cleanup{std::get<ir::JsonObjectMembers>(transfer::move(parsed))};
    auto const* fields = &cleanup.fields;
    auto schema = field(fields, "schema_version");
    // The old snapshot validator accepts either the canonical string "1"
    // or numeric 1. Keep both exact encodings; never rewrite the payload.
    if (fields->size() != 8 || (!schema || (*schema != "1" && as_string(schema) != "1")) ||
        !object(field(fields, "modules")))
        return Receipt{Code::invalid_snapshot};
    std::optional<std::size_t> mismatch;
    for (std::size_t i = 0; i < identity_names.size(); ++i) {
        auto raw = field(fields, identity_names[i]);
        bool equal;
        if (i == 3 || i == 4) {
            auto number = unsigned_identity(raw, i == 3);
            if (!number)
                return Receipt{Code::invalid_snapshot, {}, identity_names[i]};
            equal = std::to_string(*number) == (*expected)[i];
        } else {
            auto value = as_string(raw);
            if (!value)
                return Receipt{Code::invalid_snapshot, {}, identity_names[i]};
            fern::Cleansed identity(*transfer::move(value));
            if (text::strip(identity.value).empty())
                return Receipt{Code::invalid_snapshot, {}, identity_names[i]};
            equal = identity.value == (*expected)[i];
        }
        if (!equal && !mismatch)
            mismatch.emplace(i);
    }
    // Shape errors win over mismatch, as in the portable validator. Keep
    // only the field index, never a detached mismatched private identity.
    if (mismatch)
        return Receipt{Code::snapshot_identity_mismatch, {}, identity_names[*mismatch]};
    return {};
}
// Both consumers use exactly the same public envelope and authenticated
// snapshot contract. The stopped history reader can keep one scoped key.
struct PublicEnvelope {
    std::array<std::string, 6> identity;
    std::uint64_t sequence{}, fencing{};
    std::string ciphertext;
};
using EnvelopeOutcome = std::variant<Receipt, PublicEnvelope>;
inline EnvelopeOutcome decode_identity(ir::JsonObjectMembers const* fields, Code failure) {
    PublicEnvelope selected;
    for (std::size_t i = 0; i < identity_names.size(); ++i) {
        auto raw = field(fields, identity_names[i]);
        if (i == 3 || i == 4) {
            auto value = unsigned_identity(raw, false);
            if (!value)
                return Receipt{failure, {}, identity_names[i]};
            selected.identity[i].assign(std::to_string(*value));
            if (i == 3)
                selected.sequence = *value;
            else
                selected.fencing = *value;
        } else {
            auto value = as_string(raw);
            if (!value || text::strip(*value).empty())
                return Receipt{failure, {}, identity_names[i]};
            selected.identity[i].assign(*transfer::move(value));
        }
    }
    return selected;
}
inline EnvelopeOutcome decode_envelope(std::string_view envelope) {
    if (envelope.size() > p::max_record * 4 / 3 + 4096)
        return Receipt{Code::invalid_envelope};
    auto outer = ir::split_json_object_strict(envelope);
    auto* fields = std::get_if<ir::JsonObjectMembers>(&outer);
    if (!fields || fields->size() != 10 || as_string(field(fields, "schema_version")) != "8" ||
        as_string(field(fields, "cipher")) != "fernet" || !object(field(fields, "metrics")))
        return Receipt{Code::invalid_envelope};
    auto decoded = decode_identity(fields, Code::invalid_envelope);
    if (auto* failure = std::get_if<Receipt>(&decoded))
        return Receipt{failure->code, {}, std::exchange(failure->field, {}), failure->system};
    auto selected = std::get<PublicEnvelope>(transfer::move(decoded));
    auto ciphertext = as_string(field(fields, "ciphertext"));
    if (!ciphertext || ciphertext->empty())
        return Receipt{Code::invalid_envelope};
    return PublicEnvelope{std::exchange(selected.identity, {}), selected.sequence, selected.fencing,
                          *transfer::move(ciphertext)};
}
inline Receipt authenticate_envelope(PublicEnvelope envelope, fern::Key const* key) {
    auto opened = key->open(std::exchange(envelope.ciphertext, {}), p::max_record);
    if (auto* failure = std::get_if<fern::Failure>(&opened))
        return {Code::authentication, {}, {}, static_cast<int>(*failure)};
    auto* raw = std::get_if<std::string>(&opened);
    if (!raw)
        return {Code::authentication};
    fern::Cleansed plaintext(std::get<std::string>(transfer::move(opened)));
    auto parsed = ir::split_json_object_strict(plaintext.value);
    if (!std::holds_alternative<ir::JsonObjectMembers>(parsed))
        return {Code::invalid_private};
    FragmentCleanup cleanup{std::get<ir::JsonObjectMembers>(transfer::move(parsed))};
    auto const* private_fields = &cleanup.fields;
    for (std::size_t i = 0; i < identity_names.size(); ++i) {
        auto value = field(private_fields, identity_names[i]);
        if (i == 3 || i == 4) {
            auto number = unsigned_identity(value, false);
            if (!number || std::to_string(*number) != envelope.identity[i])
                return {Code::identity_mismatch, {}, identity_names[i]};
        } else {
            auto decoded = as_string(value);
            if (!decoded)
                return {Code::identity_mismatch, {}, identity_names[i]};
            fern::Cleansed identity(*transfer::move(decoded));
            if (identity.value != envelope.identity[i])
                return {Code::identity_mismatch, {}, identity_names[i]};
        }
    }
    if (!object(field(private_fields, "coroutine_state")))
        return {Code::missing_coroutine};
    auto snapshot = field(private_fields, "runtime_snapshot");
    if (!object(snapshot))
        return {Code::missing_snapshot};
    if (auto failed = validate_snapshot(*snapshot, &envelope.identity))
        return {failed->code, {}, std::exchange(failed->field, {}), failed->system};
    return {Code::ok, std::exchange(plaintext.value, {}), {}};
}
inline Receipt authenticate(std::string root, std::string envelope) {
    auto admitted = decode_envelope(envelope);
    if (std::holds_alternative<Receipt>(admitted))
        return std::get<Receipt>(transfer::move(admitted));
    auto derived = checkpoint_key(transfer::move(root));
    auto* key = std::get_if<fern::Key>(&derived);
    if (!key)
        return {Code::authentication};
    auto result = authenticate_envelope(std::get<PublicEnvelope>(transfer::move(admitted)), key);
    return {result.code, std::exchange(result.plaintext, {}), std::exchange(result.field, {}),
            result.system};
}
inline SealReceipt seal(std::string root, std::string raw) {
    fern::Cleansed plaintext(transfer::move(raw));
    if (plaintext.value.empty() || plaintext.value.size() > p::max_record)
        return {Code::invalid_private};
    auto parsed = ir::split_json_object_strict(plaintext.value);
    if (!std::holds_alternative<ir::JsonObjectMembers>(parsed))
        return {Code::invalid_private};
    FragmentCleanup cleanup{std::get<ir::JsonObjectMembers>(transfer::move(parsed))};
    auto const* fields = &cleanup.fields;
    auto decoded = decode_identity(fields, Code::invalid_private);
    if (auto* failure = std::get_if<Receipt>(&decoded))
        return {failure->code, {}, std::exchange(failure->field, {}), failure->system};
    auto identity = std::get<PublicEnvelope>(transfer::move(decoded));
    auto state = field(fields, "coroutine_state"), snapshot = field(fields, "runtime_snapshot");
    if (!object(state))
        return {Code::missing_coroutine};
    if (!object(snapshot))
        return {Code::missing_snapshot};
    if (auto failure = validate_snapshot(*snapshot, &identity.identity))
        return {failure->code, {}, std::exchange(failure->field, {}), failure->system};
    auto split_state = ir::split_json_object_strict(*state);
    if (!std::holds_alternative<ir::JsonObjectMembers>(split_state))
        return {Code::missing_coroutine};
    FragmentCleanup state_cleanup{std::get<ir::JsonObjectMembers>(transfer::move(split_state))};
    auto const* state_fields = &state_cleanup.fields;
    ir::Json metrics = ir::Json::object();
    for (auto name : {"llm_round_count", "tool_call_count"}) {
        auto value = field(state_fields, name);
        auto count = value ? unsigned_identity(value, true) : std::optional<std::uint64_t>{0};
        if (!count)
            return {Code::invalid_metric, {}, name};
        wire_json::put(&metrics, name, *count);
    }
    // The host already provisions the runtime key before the read-only role
    // sandbox. This selected codec cannot create, replace or export a key.
    auto derived = checkpoint_key(transfer::move(root));
    auto* key = std::get_if<fern::Key>(&derived);
    if (!key)
        return {Code::encryption, {}, {}, std::get<KeyFailure>(derived).system};
    auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    if (timestamp < 0)
        return {Code::encryption};
    auto encrypted = key->seal(std::exchange(plaintext.value, {}),
                               static_cast<std::uint64_t>(timestamp), p::max_record);
    auto* ciphertext = std::get_if<std::string>(&encrypted);
    if (!ciphertext)
        return {Code::encryption, {}, {}, static_cast<int>(std::get<fern::Failure>(encrypted))};
    ir::Json envelope{{"schema_version", "8"},
                      {"cipher", "fernet"},
                      {"metrics", transfer::move(metrics)},
                      {"ciphertext", std::get<std::string>(transfer::move(encrypted))}};
    for (std::size_t i = 0; i < identity_names.size(); ++i) {
        if (i == 3)
            wire_json::put(&envelope, identity_names[i], identity.sequence);
        else if (i == 4)
            wire_json::put(&envelope, identity_names[i], identity.fencing);
        else
            wire_json::put(&envelope, identity_names[i], std::exchange(identity.identity[i], {}));
    }
    return {Code::ok, envelope.dump()};
}
}
