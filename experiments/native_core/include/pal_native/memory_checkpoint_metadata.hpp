#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace pal::native_v1::persistence::memory_metadata {
struct Query {
  std::vector<unsigned char> bytes;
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
enum class Code { ok, invalid_wire, unknown_field, invalid_epoch, invalid_background, invalid_receipts, invalid_receipt, invalid_field, identity_mismatch };
struct Receipt {
  Code code = Code::ok;
  std::string field;
  std::uint64_t context_epoch{};
  std::vector<std::string> background_ids;
  std::vector<CompactionRecord> receipts;
};
[[nodiscard]] Receipt decode(Query query) noexcept;
}
