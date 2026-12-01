#pragma once
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#define SM_DEF "history_cut_txn.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::history {
struct OwnerStamp {
  std::string incarnation, cut_id;
  std::uint64_t whole = 0, intra = 0, revision = 0, generation = 0;
  friend bool operator==(OwnerStamp const&, OwnerStamp const&) = default;
};
enum class Change : int { promote = 1, install = 2, reset = 3, restore = 4 };
enum class Status : int { ok = 0, invalid = 1, stale = 2, busy = 3, exhausted = 4, wrong_ticket = 5, wrong_owner = 6 };
struct Ticket {
  std::uint64_t value = 0;
  friend bool operator==(Ticket, Ticket) = default;
};
struct PrepareReceipt {
  Status status;
  Ticket ticket;
};
struct ReadReceipt {
  Status status;
  std::optional<OwnerStamp> stamp;
};
struct CutTxn final : jacquard::HistoryCutTxn::Machine<CutTxn> {
  struct Rules {
    constexpr bool operator()(trans_t<State::Idle, Event::Prepare, State::Prepared>, CutTxn&) const noexcept { return true; }
    constexpr bool operator()(trans_t<State::Prepared, Event::Publish, State::Idle>, CutTxn&) const noexcept { return true; }
    constexpr bool operator()(trans_t<State::Prepared, Event::Abort, State::Idle>, CutTxn&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(CutTxn::validate_rulebook());

// Value authority, not a duplicate L1 payload store. The existing owner-loop
// validates history membership/closed prefix and provides the prepared next
// stamp. A reservation fences other metadata writers until publish or abort.
class CutAuthority final {
  struct Pending {
    Ticket ticket;
    OwnerStamp next;
  };
  const std::thread::id owner_ = std::this_thread::get_id();
  OwnerStamp current_;
  CutTxn txn_;
  std::optional<Pending> pending_;
  std::uint64_t next_ticket_ = 1;
  static bool identity(std::string const& id) noexcept { return id.find_first_not_of(" \t\r\n\v\f") != id.npos && id.find('\0') == id.npos; }
  static bool valid(OwnerStamp const& s) noexcept { return identity(s.incarnation) && identity(s.cut_id); }
  static bool advances(std::uint64_t old, std::uint64_t next) noexcept { return old != std::numeric_limits<std::uint64_t>::max() && next == old + 1; }
  static bool valid_change(Change kind, OwnerStamp const& a, OwnerStamp const& b) noexcept {
    if(!valid(b)) return false;
    switch(kind) {
    case Change::promote:
      return a.incarnation == b.incarnation && a.generation == b.generation && advances(a.revision, b.revision) && a.cut_id != b.cut_id &&
             (b.whole > a.whole || (b.whole == a.whole && b.intra > a.intra));
    case Change::install:
      return a.incarnation == b.incarnation && advances(a.revision, b.revision) && advances(a.generation, b.generation) && a.cut_id != b.cut_id &&
             b.whole == 1 && b.intra == 0;
    case Change::reset:
      return a.incarnation != b.incarnation && a.cut_id != b.cut_id && b.whole == 0 && b.intra == 0 && b.revision == 0 && b.generation == 0;
    case Change::restore:
      // Physical-history bounds are a separate owner-loop guard before
      // an already-validated restore requests publication.
      return true;
    }
    return false;
  }
  bool on_owner() const noexcept { return owner_ == std::this_thread::get_id(); }

public:
  explicit CutAuthority(OwnerStamp initial) : current_(std::move(initial)) {}
  CutAuthority(CutAuthority const&) = delete;
  CutAuthority& operator=(CutAuthority const&) = delete;
  [[nodiscard]] ReadReceipt read() const {
    if(!on_owner()) return {Status::wrong_owner, {}};
    if(!valid(current_)) return {Status::invalid, {}};
    return {Status::ok, current_};
  }
  [[nodiscard]] PrepareReceipt prepare(Change kind, OwnerStamp const& expected, OwnerStamp next) noexcept {
    if(!on_owner()) return {Status::wrong_owner, {}};
    if(!valid(current_)) return {Status::invalid, {}};
    if(txn_.state() != CutTxn::State::Idle) return {Status::busy, {}};
    if(current_ != expected) return {Status::stale, {}};
    if(!valid_change(kind, current_, next)) return {Status::invalid, {}};
    if(!next_ticket_) return {Status::exhausted, {}};
    Ticket ticket{next_ticket_};
    // Moves into the reserved slot do not allocate. The guarded metadata
    // prepare never runs an external effect or reenters the machine.
    pending_.emplace(Pending{ticket, std::move(next)});
    if(!txn_.dispatch<CutTxn::Event::Prepare>()) {
      pending_.reset();
      return {Status::invalid, {}};
    }
    ++next_ticket_;
    return {Status::ok, ticket};
  }
  [[nodiscard]] Status publish(Ticket ticket) noexcept {
    if(!on_owner()) return Status::wrong_owner;
    if(!pending_ || pending_->ticket != ticket || txn_.state() != CutTxn::State::Prepared) return Status::wrong_ticket;
    if(!txn_.dispatch<CutTxn::Event::Publish>()) return Status::invalid;
    current_ = std::move(pending_->next);
    pending_.reset();
    return Status::ok;
  }
  [[nodiscard]] Status abort(Ticket ticket) noexcept {
    if(!on_owner()) return Status::wrong_owner;
    if(!pending_ || pending_->ticket != ticket || txn_.state() != CutTxn::State::Prepared) return Status::wrong_ticket;
    if(!txn_.dispatch<CutTxn::Event::Abort>()) return Status::invalid;
    pending_.reset();
    return Status::ok;
  }
};
static_assert(std::is_nothrow_move_constructible_v<OwnerStamp>);
static_assert(std::is_nothrow_move_assignable_v<OwnerStamp>);
} // namespace pal::native_v1::history
