#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "pal_native/archive_range.hpp"
#include "pal_native/archive_plan.hpp"

namespace pal::native_v1::persistence::archive_outbox {
// The local encrypted archive task ledger is independent of execution and
// model state. Plaintext JSON is an opaque codec value at this boundary.
enum class Code { ok, missing, invalid, io, busy, authentication, limit, unavailable, stale, conflict };
enum class Extent { not_applied, committed, unknown };
struct Receipt {
  Code code{};
  Extent extent{};
  int system{}, cleanup{};
};
struct NameQuery {
  std::string root, name;
};
struct Inventory {
  Receipt receipt;
  std::vector<std::string> names;
};
struct Record {
  std::string name, plaintext;
};
struct ReadReceipt {
  Receipt receipt;
  std::vector<Record> records;
};
struct Write {
  std::string operation, plaintext;
  std::uint64_t timestamp{};
};
// Staging owns the prepared state and all publication version fields.
// The input is canonical authored JSON, not a storage/envelope record.
struct Stage {
  std::string operation, authored;
  std::uint64_t timestamp{};
  bool ranges{};
};
struct ResetTarget {
  std::string operation, target;
  std::uint64_t timestamp{};
};
// A versioned native task binds the exact authenticated predecessor and
// the typed range proof. The C++ owner authors the durable plan itself.
struct Task {
  std::string operation, expected, recorded_at;
  std::uint64_t timestamp{};
  std::vector<archive_range::Partition> partitions;
};
// The caller only supplies calendar grouping and canonical row bytes.
struct DailyPartition {
  std::string day;
  std::optional<archive_range::Boundary> fresh_base;
  std::string rows;
};
struct DailyTask {
  std::string operation, expected, recorded_at, timezone;
  std::uint64_t timestamp{};
  std::vector<DailyPartition> partitions;
};
// The calendar adapter contributes only a date per authenticated row and
// cold boundary evidence. Native owns the canonical row bytes.
struct CalendarPartition {
  std::string day;
  std::optional<archive_range::Boundary> fresh_base;
};
struct CalendarTask {
  std::string operation, expected_digest, recorded_at, timezone;
  std::uint64_t timestamp{};
  std::vector<std::string> row_days;
  std::vector<CalendarPartition> partitions;
};
enum class TaskStage { complete, admission, validation, persist, publish, retire };
struct TaskReceipt {
  TaskStage stage{};
  Receipt outbox;
  archive_range::BatchReceipt ranges;
};
struct DailyReceipt {
  TaskReceipt receipt;
  std::vector<archive_range::Proof> proofs;
};
struct Checkpoint {
  std::string incarnation;
  std::vector<archive::RecordKey> live;
  std::vector<std::string> compact_ids;
};
enum class Mode { legacy, ranges, calendar };
struct Pending {
  std::string name, operation, timezone, digest;
  archive::State state{};
  Mode mode{};
  bool planned{};
  archive::Disposition disposition{};
  std::vector<std::optional<std::string>> timestamps;
  std::optional<std::string> cold_payload;
};
struct PlanReceipt {
  Receipt receipt;
  std::vector<Pending> entries;
};
struct ExpectedRecord {
  std::string name, digest;
};
struct Promotion {
  ExpectedRecord expected;
  Checkpoint checkpoint;
  std::uint64_t timestamp{};
};
struct RevisionReceipt {
  Receipt receipt;
  std::string digest;
};
[[nodiscard]] Inventory inventory(std::string root) noexcept;
[[nodiscard]] Receipt exists(NameQuery value) noexcept;
[[nodiscard]] Receipt synchronize(std::string root) noexcept;
[[nodiscard]] Receipt retire(NameQuery value) noexcept;

class Owner {
  struct KeyState;
  const std::string root_;
  std::unique_ptr<KeyState> key_;
  Receipt status_;

public:
  Owner(std::string root, std::vector<unsigned char> master) noexcept;
  ~Owner();
  Owner(Owner const&) = delete;
  Owner& operator=(Owner const&) = delete;
  [[nodiscard]] Receipt status() const noexcept { return status_; }
  [[nodiscard]] ReadReceipt read(std::string name) const noexcept;
  [[nodiscard]] ReadReceipt read_all() const noexcept;
  [[nodiscard]] Receipt write(Write value) const noexcept;
  [[nodiscard]] Receipt stage(Stage value) const noexcept;
  [[nodiscard]] Receipt set_reset_target(ResetTarget value) const noexcept;
  [[nodiscard]] PlanReceipt classify(Checkpoint value) const noexcept;
  [[nodiscard]] RevisionReceipt promote(Promotion value) const noexcept;
  [[nodiscard]] Receipt retire_expected(ExpectedRecord value) const noexcept;
  [[nodiscard]] TaskReceipt complete(Task value) const noexcept;
  [[nodiscard]] DailyReceipt complete_daily(DailyTask value) const noexcept;
  [[nodiscard]] DailyReceipt complete_calendar(CalendarTask value) const noexcept;
};
}
