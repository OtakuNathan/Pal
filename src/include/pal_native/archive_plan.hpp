#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pal::native_v1::persistence::archive {
// Read-only durable identity facts, never dialogue body or filesystem effects.
using RecordKey = std::pair<std::string, std::string>;
enum class Kind { compact, reset };
enum class State { prepared, committed };
struct Batch {
    Kind kind{};
    State state{};
    std::string operation_id, source;
    std::optional<std::string> target;
    std::vector<std::string> message_ids;
};
struct RowFacts {
    std::optional<std::string> type, identity, source;
};
// Shape facts from the already authenticated plaintext. The converter does
// not read body fields, and the contract cannot access any filesystem.
struct AdmissionQuery {
    std::string filename;
    std::optional<std::string> kind, state, operation, source, target, timezone;
    std::optional<std::vector<RowFacts>> rows;
};
enum class AdmissionCode { ok, invalid_batch, invalid_record, hash_unavailable };
struct AdmissionReceipt {
    AdmissionCode code = AdmissionCode::ok;
    std::optional<Batch> batch;
};
[[nodiscard]] AdmissionReceipt admit(AdmissionQuery query) noexcept;
struct Query {
    std::string incarnation;
    std::vector<RecordKey> live;
    std::vector<std::string> compact_ids;
    std::vector<Batch> batches;
};
struct AuthenticatedQuery {
    std::string incarnation;
    std::vector<RecordKey> live;
    std::vector<std::string> compact_ids;
    std::vector<AdmissionQuery> batches;
};
enum class Disposition { publish, retire_covered, verify_published, overlap };
struct Decision {
    std::size_t index{};
    Disposition disposition{};
};
enum class Code { ok, invalid, invalid_batch, invalid_record, hash_unavailable };
struct Receipt {
    Code code = Code::ok;
    std::vector<Decision> decisions;
};
// Pure classification over one persisted snapshot. No state transition or I/O.
[[nodiscard]] Receipt plan(Query query) noexcept;
// Validate the complete authenticated inventory before classifying any row.
[[nodiscard]] Receipt admit_and_plan(AuthenticatedQuery query) noexcept;
}
