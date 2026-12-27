#pragma once
#include "transfer.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <variant>
#include <utility>

namespace pal::native_v1::persistence::archive_range {
// Immutable append proof. A day is a canonical date (or undated), never
// an arbitrary path. The archive directory is rooted at the runtime.
struct Stamp {
    std::uint64_t device{}, inode{}, size{};
    std::int64_t mseconds{}, mnano{}, cseconds{}, cnano{};
    friend bool operator==(Stamp, Stamp) = default;
};
struct Boundary {
    std::optional<Stamp> stamp;
    std::string anchor;
    bool complete{};
    friend bool operator==(Boundary, Boundary) = default;
};
// Exceptional late-archive proof: read only the requested day identities.
// It never authors a range or interprets archive bodies.
using RecordKey = std::pair<std::string, std::string>;
struct DayMembership {
    std::string day;
    std::vector<RecordKey> keys;
};
struct MembershipQuery {
    std::string root;
    std::vector<DayMembership> days;
};
struct Probe {
    std::string root, day;
};
struct Publish {
    std::string root, day;
    Boundary base;
    std::string digest, content;
};
enum class Code { ok, invalid, io, busy, conflict, digest_unavailable, unavailable, incomplete };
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
struct Proof {
    std::string day;
    Boundary base;
    std::uint64_t size{};
    std::string digest;
};
struct PublishBatch {
    std::string root;
    std::vector<Partition> partitions;
};
struct MembershipReceipt {
    Receipt receipt;
    bool covered{};
};
[[nodiscard]] MembershipReceipt verify_membership(MembershipQuery value) noexcept;
struct CursorProbe {
    Receipt receipt;
    bool known{};
};
enum class BatchStage { complete, validation, directory, range, cursor, boundary };
struct BatchReceipt {
    BatchStage stage{};
    std::size_t index{};
    Receipt refusal;
    std::vector<Receipt> joined;
    int cleanup{};
};
// Validation consumes the bytes and yields a sealed, move-only batch.
// The outbox task persists its proof before the only publication call.
class ValidatedBatch {
    PublishBatch value_;
    explicit ValidatedBatch(PublishBatch value) noexcept : value_(transfer::move(value)) {}
    friend std::variant<ValidatedBatch, BatchReceipt> validate_batch(PublishBatch value) noexcept;
    friend std::variant<ValidatedBatch, BatchReceipt> author_batch(PublishBatch value) noexcept;
    friend BatchReceipt publish_validated(ValidatedBatch value) noexcept;

  public:
    ValidatedBatch(ValidatedBatch const&) = delete;
    ValidatedBatch& operator=(ValidatedBatch const&) = delete;
    ValidatedBatch(ValidatedBatch&&) noexcept = default;
    ValidatedBatch& operator=(ValidatedBatch&&) = delete;
    [[nodiscard]] std::vector<Proof> proofs() const;
    [[nodiscard]] std::size_t size() const noexcept {
        return value_.partitions.size();
    }
};
[[nodiscard]] std::variant<ValidatedBatch, BatchReceipt>
validate_batch(PublishBatch value) noexcept;
// Derive every digest once from owner-authored bytes before publication.
[[nodiscard]] std::variant<ValidatedBatch, BatchReceipt> author_batch(PublishBatch value) noexcept;
[[nodiscard]] BatchReceipt publish_validated(ValidatedBatch value) noexcept;
[[nodiscard]] CursorProbe probe_cursor(Probe value) noexcept;
// Join the known cursor or cold-validate an externally changed daily file.
// Never author a range on an incomplete or malformed predecessor.
[[nodiscard]] Receipt prepare_boundary(Probe value) noexcept;
[[nodiscard]] BatchReceipt publish_batch(PublishBatch value) noexcept;
// Read only the last bounded block at the current extent.
[[nodiscard]] Receipt probe(Probe value) noexcept;
// The caller MUST durably bind this exact proof/content before publication.
// Resume only matching bytes at the same extent. Never truncate or guess.
[[nodiscard]] Receipt publish(Publish value) noexcept;
}
