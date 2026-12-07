#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::persistence::archive_range {
// Immutable append proof. A day is a canonical date (or undated), never
// an arbitrary path. The archive directory is rooted at the runtime.
struct Stamp {
  std::uint64_t device{}, inode{}, size{};
  std::int64_t mseconds{}, mnano{}, cseconds{}, cnano{};
  bool operator==(Stamp const&) const = default;
};
struct Boundary {
  std::optional<Stamp> stamp;
  std::string anchor;
  bool complete{};
  bool operator==(Boundary const&) const = default;
};
struct Probe {
  std::string root, day;
};
struct Publish {
  std::string root, day;
  Boundary base;
  std::string digest, content;
};
enum class Code { ok, invalid, io, busy, conflict, digest_unavailable, unavailable };
enum class Extent { not_applied, committed, unknown };
struct Receipt {
  Code code{};
  Extent extent{};
  int system{};
  std::uint64_t written{};
  Boundary boundary;
};
// One immutable outbox task owns all ordered date partitions. No
// individual partition is retired independently by the caller.
struct Partition {
  std::string day;
  Boundary base;
  std::string digest, content;
};
struct PublishBatch {
  std::string root;
  std::vector<Partition> partitions;
};
struct CursorProbe {
  Receipt receipt;
  bool known{};
};
enum class BatchStage { complete, validation, directory, range, cursor };
struct BatchReceipt {
  BatchStage stage{};
  std::size_t index{};
  Receipt refusal;
  std::vector<Receipt> joined;
  int cleanup{};
};
[[nodiscard]] CursorProbe probe_cursor(Probe value) noexcept;
[[nodiscard]] BatchReceipt publish_batch(PublishBatch value) noexcept;
// Read only the last bounded block at the current extent.
[[nodiscard]] Receipt probe(Probe value) noexcept;
// The caller MUST durably bind this exact proof/content before publication.
// Resume only matching bytes at the same extent. Never truncate or guess.
[[nodiscard]] Receipt publish(Publish value) noexcept;
}
