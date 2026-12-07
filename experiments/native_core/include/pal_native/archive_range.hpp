#pragma once
#include <cstdint>
#include <optional>
#include <string>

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
enum class Code { ok, invalid, io, busy, conflict, digest_unavailable };
enum class Extent { not_applied, committed, unknown };
struct Receipt {
  Code code{};
  Extent extent{};
  int system{};
  std::uint64_t written{};
  Boundary boundary;
};
// Read only the last bounded block at the current extent.
[[nodiscard]] Receipt probe(Probe value) noexcept;
// The caller MUST durably bind this exact proof/content before publication.
// Resume only matching bytes at the same extent. Never truncate or guess.
[[nodiscard]] Receipt publish(Publish value) noexcept;
}
