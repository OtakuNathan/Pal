#pragma once
#include "pal_native/prompt_ir.hpp"
#include <compare>
#include <array>
#include <cmath>

namespace pal::native_v1::model::anthropic_cache {
enum class Root : std::uint8_t { system, messages };
struct Path {
  Root root;
  std::uint64_t item;
  std::optional<std::uint64_t> block; // system block is addressed by item alone
  friend auto operator<=>(Path, Path) = default;
};
enum class Parent : std::uint8_t { unknown, text, user, assistant, system };
struct SpanFact {
  std::string message_id, fingerprint;
  std::uint64_t tokens = 0, position = 0;
  std::optional<Path> target;
  ir::Region region = ir::Region::unspecified;
  bool complete = false;
  Parent parent = Parent::unknown;
  [[nodiscard]] bool cacheable() const noexcept { return target && !fingerprint.empty() && tokens; }
};
using Fact = std::optional<SpanFact>;
enum class Ttl : std::uint8_t { hour, five_minutes };
enum class Track : std::uint8_t { anchor, frontier };
enum class Decision : std::uint8_t {
  unavailable,
  submitted_reuse,
  below_provider_minimum,
  economic_advance,
  economic_batching,
  target_unavailable,
  slot_deferred
};
enum class Label : std::uint8_t { stable, anchor_submitted, frontier_submitted, anchor_candidate, frontier_candidate };
struct Economics {
  std::uint64_t minimum = 1024, threshold = 1024;
  double read = .10, anchor_write = 2., frontier_write = 1.25;
  [[nodiscard]] bool valid() const noexcept {
    return std::isfinite(read) && read >= 0 && std::isfinite(anchor_write) && anchor_write >= 0 && std::isfinite(frontier_write) && frontier_write >= 0;
  }
};
struct Epoch {
  std::string turn, fingerprint;
  friend bool operator==(Epoch, Epoch) = default;
};
struct TrackPlan {
  Track track;
  Ttl ttl;
  Decision decision = Decision::unavailable;
  std::optional<Epoch> epoch = {};
  Fact submitted = {}, target = {};
  bool candidate = false;
  std::uint64_t base = 0, delta = 0, projected = 0;
  double net = 0.;
};
struct Breakpoint {
  Label label = Label::stable;
  Ttl ttl = Ttl::hour;
  SpanFact span;
  [[nodiscard]] auto position() const noexcept { return span.position; }
};
class Points {
  std::array<Breakpoint, 4> values_;
  std::size_t count_ = 0;

public:
  [[nodiscard]] std::size_t size() const noexcept { return count_; }
  auto begin() noexcept { return values_.begin(); }
  auto end() noexcept { return values_.begin() + static_cast<std::ptrdiff_t>(count_); }
  auto begin() const noexcept { return values_.begin(); }
  auto end() const noexcept { return values_.begin() + static_cast<std::ptrdiff_t>(count_); }
  bool push(Breakpoint point) {
    if(count_ == values_.size()) return false;
    // Points crosses the shape image boundary. Keep the fixed layout and
    // publish the slot only once its complete span has been recorded.
    auto* slot = &values_[count_];
    slot->label = point.label;
    slot->ttl = point.ttl;
    slot->span.message_id.assign(std::exchange(point.span.message_id, {}));
    slot->span.fingerprint.assign(std::exchange(point.span.fingerprint, {}));
    slot->span.tokens = point.span.tokens;
    slot->span.position = point.span.position;
    if(point.span.target) slot->span.target.emplace(*point.span.target);
    else slot->span.target.reset();
    slot->span.region = point.span.region;
    slot->span.complete = point.span.complete;
    slot->span.parent = point.span.parent;
    ++count_;
    return true;
  }
};
struct ScopeKey {
  std::string logical_scope, turn;
  friend auto operator<=>(ScopeKey, ScopeKey) = default;
};
struct Ticket {
  ScopeKey scope;
  std::uint64_t incarnation = 0, sequence = 0;
  friend bool operator==(Ticket, Ticket) = default;
};
struct Plan {
  Ticket ticket;
  TrackPlan anchor{Track::anchor, Ttl::hour}, frontier{Track::frontier, Ttl::five_minutes};
  Points points;
  std::uint64_t estimated_prefix_tokens = 0;
};
// Bounded, immutable observation of the sole economic owner. No span
// payload or mutable TrackState crosses the reporting boundary.
struct TrackObservation {
  bool submitted = false;
  std::uint64_t submitted_tokens = 0, accumulated = 0, submitted_at_ms = 0, submitted_sequence = 0, last_recorded_sequence = 0;
};
struct LedgerObservation {
  std::uint64_t observed_at_ms = 0, last_success = 0;
  TrackObservation anchor, frontier;
};
enum class SettlementKind : std::uint8_t { credited, stale };
struct SettlementEvidence {
  Ticket ticket;
  SettlementKind kind;
  std::optional<LedgerObservation> observation;
  bool keepalive_available = false;
};
// Request-local evidence from the exact shape-authored raw prefix and
// the physical marked upload. A receipt does not grant L1 acceptance.
struct Evidence {
  Plan plan;
  std::array<std::string, 4> applied;
  std::size_t applied_count = 0;
  std::uint64_t estimated_context_tokens = 0;
  std::array<std::size_t, 3> lookup_probes{};
  LedgerObservation observation;
  bool gateway = false;
};
}
