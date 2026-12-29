#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::persistence::manifest {
// Configuration facts only: no callback, tool, or executable state is
// carried by this immutable checkpoint manifest.
struct Module {
    std::string id, schema;
    std::vector<std::string> readable;
    std::int64_t order{};
    friend bool operator==(Module, Module) = default;
};
struct StoredModule {
    std::string id, schema;
    bool record{}, payload{};
};
enum class Mode { compile, exact, upgrade };
struct Query {
    std::string host;
    std::vector<Module> current;
    Mode mode;
    std::string stored_digest;
    std::vector<StoredModule> stored;
};
enum class Code {
    ok,
    invalid_descriptor,
    duplicate_module,
    module_set,
    invalid_record,
    unsupported_schema,
    invalid_payload,
    hash_unavailable,
    hash_mismatch
};
struct Receipt {
    Code code = Code::ok;
    std::string digest{}, legacy_digest{};
    bool add_checklist = false;
    std::vector<std::string> order{};
    std::string module{};
    std::vector<std::string> missing{}, extra{}, duplicates{};
};
[[nodiscard]] Receipt plan(Query query) noexcept;

// Cold, detached journal receipt. The original authenticated identity must
// agree before any explicitly supported envelope migration is selected.
struct RecoveryQuery {
    Query descriptors;
    std::uint64_t sequence{};
    std::string stored_digest;
    std::vector<unsigned char> snapshot;
    bool detach_history = false;
};
enum class RecoveryCode {
    ok,
    invalid_header,
    identity_mismatch,
    invalid_manifest,
    encode_failure,
    invalid_history
};
struct RecoveryReceipt {
    RecoveryCode code = RecoveryCode::ok;
    Receipt manifest{};
    bool upgraded = false;
    std::vector<unsigned char> snapshot{};
    // Only the admitted memory records, never a second module payload.
    std::vector<unsigned char> history{};
    std::uint64_t history_count = 0;
    // Detached owner metadata. Only the small cut descriptor remains in
    // the module shell. Unknown fields travel with the metadata for refusal.
    std::vector<unsigned char> memory_metadata{};
    // Empty means no saved cut. Otherwise the normalized legacy root value
    // travels directly into the private History candidate, not a module DTO.
    std::vector<unsigned char> history_root{};
};

// Owner-local memoization of a pure manifest compile; no module handles,
// callback references or stored snapshot facts are retained. The resident
// owns the instance on its main lane; callers must not share it across lanes.
class Owner {
    struct Entry {
        std::string host;
        std::vector<Module> current;
        Receipt compiled;
    };
    const unsigned version_;
    std::optional<Entry> entry_;

  public:
    explicit Owner(unsigned version) noexcept : version_(version) {}
    [[nodiscard]] Receipt query(Query value) noexcept;
    [[nodiscard]] RecoveryReceipt admit_recovery(RecoveryQuery value) noexcept;
};

// Full snapshot header values only. Module payloads are deliberately absent:
// the modules field carries an empty object or an invalid shape marker.
struct HeaderQuery {
    std::vector<unsigned char> snapshot, expected;
};
enum class HeaderCode { ok, invalid, identity_mismatch };
[[nodiscard]] HeaderCode validate_header(HeaderQuery query) noexcept;
}
