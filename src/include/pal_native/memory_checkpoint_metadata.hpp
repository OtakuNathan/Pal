#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include "thread_affinity.hpp"
#include <vector>

namespace pal::native_v1::persistence::memory_metadata {
enum class Projection { opaque, retired, detached_retired };
struct Query {
    std::vector<unsigned char> bytes;
    Projection projection = Projection::opaque;
};
// Detached durable facts only; no compaction or publication operation.
struct CompactionRecord {
    std::string op_id, status;
    std::uint64_t epoch_before{}, epoch_after{};
    std::string summary_source_id, source_stamp, successor_turn_id;
    std::uint64_t successor_revision{};
    std::vector<std::string> removed_turn_ids, removed_result_refs;
    std::string cleanup_status, created_at;
};
enum class Code {
    ok,
    invalid_wire,
    unknown_field,
    invalid_epoch,
    invalid_background,
    invalid_receipts,
    invalid_receipt,
    invalid_field,
    identity_mismatch,
    invalid_legacy_projection,
    wrong_owner,
    missing_receipt
};
struct Receipt {
    Code code = Code::ok;
    std::string field;
    std::uint64_t context_epoch{};
    std::vector<std::string> background_ids;
    std::vector<CompactionRecord> receipts;
};
[[nodiscard]] Receipt decode(Query query) noexcept;
struct AbandonedRun {
    std::string run_id, phase;
};
struct HistoryRootRecord {
    std::string incarnation, cut_id;
    std::uint64_t turn_count{}, intra_messages{}, revision{}, left_generation{};
    std::optional<AbandonedRun> abandoned;
};
struct WriteQuery {
    std::uint64_t context_epoch{};
    std::vector<std::string> background_ids;
    std::vector<CompactionRecord> receipts;
    std::optional<HistoryRootRecord> history_root{};
};
// Detached immutable write value; the journal receives an owning copy.
struct CaptureQuery {
    std::optional<HistoryRootRecord> history_root;
};
struct StorageValue {
    WriteQuery value;
};
struct CaptureReceipt {
    Code code = Code::ok;
    std::string field{};
    std::optional<WriteQuery> value{};
};
enum class EncodeCode { ok, invalid, overflow };
struct Encoded {
    EncodeCode code = EncodeCode::ok;
    std::vector<unsigned char> bytes;
};
[[nodiscard]] Encoded encode(WriteQuery query) noexcept;

// All edits apply to the current resident-owned value. Unrelated fields in
// the command must be empty; a refusal leaves the complete ledger unchanged.
enum class MutationKind {
    epoch = 1,
    replace_receipts,
    merge_receipts,
    erase_receipt,
    replace_background,
    union_background,
    subtract_background
};
struct Mutation {
    MutationKind kind;
    WriteQuery values;
    std::string receipt_id;
};

// Resident-affine passive metadata. No execution, history or archive effects.
class Owner {
    const ThreadAffinity thread_{};
    const unsigned version_;
    std::optional<Receipt> state_{std::in_place};

  public:
    Owner() : Owner(1) {}
    explicit Owner(unsigned version) : version_(version) {}
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    [[nodiscard]] Receipt read() const noexcept;
    [[nodiscard]] Receipt replace(WriteQuery query) noexcept;
    [[nodiscard]] Receipt restore(Query query) noexcept;
    [[nodiscard]] CaptureReceipt capture(CaptureQuery query) const noexcept;
    [[nodiscard]] Receipt apply(Mutation query) noexcept;
};
}
