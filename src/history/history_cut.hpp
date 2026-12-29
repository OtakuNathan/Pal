#pragma once
#include "../include/pal_native/transfer.hpp"
#include "compact_run.hpp"
#include "owner_stamp.hpp"
#include <cstdint>
#include <map>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include "../include/pal_native/thread_affinity.hpp"
#include <utility>
#define SM_DEF "history_cut_txn.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::history {
enum class Change : int { promote = 1, install = 2, reset = 3, restore = 4 };
enum class Status : int {
    ok = 0,
    invalid = 1,
    stale = 2,
    busy = 3,
    exhausted = 4,
    wrong_ticket = 5,
    wrong_owner = 6,
    duplicate_run = 7,
    terminal_run = 8,
    candidate_conflict = 9
};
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
struct AbandonedRunFact {
    std::string run_id;
    RunPhase phase;
};
struct CheckpointFacts {
    Status status;
    std::optional<OwnerStamp> stamp;
    std::optional<AbandonedRunFact> abandoned;
};
struct RunReceipt {
    Status status;
    std::optional<RunView> run;
};
struct PublishReceipt {
    Status status;
    // Only reset can retire a live run and erase its native record.
    std::optional<RunView> reset_run;
};
struct CutTxn final : jacquard::HistoryCutTxn::Machine<CutTxn> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(CutTxn::validate_rulebook());

// Value authority, not a duplicate L1 payload store. The existing owner-loop
// validates history membership/closed prefix and provides the prepared next
// stamp. A reservation fences other metadata writers until publish or abort.
class CutAuthority final {
    struct Pending {
        Ticket ticket;
        OwnerStamp next;
        Change kind;
        RunRecord* install_run;
    };
    const ThreadAffinity owner_{};
    OwnerStamp current_;
    CutTxn txn_;
    std::optional<Pending> pending_;
    std::uint64_t next_ticket_ = 1;
    std::map<std::string, RunRecord, std::less<>> runs_;
    RunRecord* active_ = nullptr;
    RunRecord* find(std::string_view id) noexcept {
        auto it = runs_.find(id);
        return it == runs_.end() ? nullptr : &it->second;
    }
    static bool identity(std::string_view id) noexcept {
        return id.find_first_not_of(" \t\r\n\v\f") != id.npos && id.find('\0') == id.npos;
    }
    static bool valid(OwnerStamp const* s) noexcept {
        return identity(s->incarnation) && identity(s->cut_id);
    }
    static bool advances(std::uint64_t old, std::uint64_t next) noexcept {
        return old != std::numeric_limits<std::uint64_t>::max() && next == old + 1;
    }
    static bool valid_change(Change kind, OwnerStamp const* a, OwnerStamp const* b) noexcept {
        if (!valid(b))
            return false;
        switch (kind) {
        case Change::promote:
            return a->incarnation == b->incarnation && a->generation == b->generation &&
                   advances(a->revision, b->revision) && a->cut_id != b->cut_id &&
                   (b->whole > a->whole || (b->whole == a->whole && b->intra > a->intra));
        case Change::install:
            return a->incarnation == b->incarnation && advances(a->revision, b->revision) &&
                   advances(a->generation, b->generation) && a->cut_id != b->cut_id &&
                   b->whole == 1 && b->intra == 0;
        case Change::reset:
            return a->incarnation != b->incarnation && a->cut_id != b->cut_id && b->whole == 0 &&
                   b->intra == 0 && b->revision == 0 && b->generation == 0;
        case Change::restore:
            // Physical-history bounds are a separate owner-loop guard before
            // an already-validated restore requests publication.
            return true;
        }
        return false;
    }
    bool on_owner() const noexcept {
        return owner_.here();
    }

  public:
    explicit CutAuthority(OwnerStamp initial) : current_(transfer::move(initial)) {}
    CutAuthority(CutAuthority const&) = delete;
    CutAuthority& operator=(CutAuthority const&) = delete;
    [[nodiscard]] ReadReceipt read() const {
        if (!on_owner())
            return {Status::wrong_owner, {}};
        if (!valid(&current_))
            return {Status::invalid, {}};
        return {Status::ok, current_};
    }
    // Checkpoint the committed cut and live compact identity from this owner,
    // not a second runtime run object. A prepared cut is not visible yet.
    [[nodiscard]] CheckpointFacts checkpoint_facts() const {
        auto receipt = read();
        if (receipt.status != Status::ok)
            return {receipt.status, {}, {}};
        if (!receipt.stamp)
            return {Status::invalid, {}, {}};
        if (!active_)
            return {Status::ok, std::exchange(receipt.stamp, {}), {}};
        auto phase = active_->machine.phase();
        if (phase != RunPhase::running && phase != RunPhase::ready)
            return {Status::invalid, {}, {}};
        for (auto run = runs_.begin(); run != runs_.end(); ++run)
            if (&run->second == active_)
                return {Status::ok, transfer::move(receipt).stamp,
                        AbandonedRunFact{run->first, phase}};
        return {Status::invalid, {}, {}};
    }
    [[nodiscard]] Status open_run(std::string id, OwnerStamp const* expected) {
        if (!on_owner())
            return Status::wrong_owner;
        if (!valid(&current_) || !identity(id))
            return Status::invalid;
        if (!current_.matches(expected))
            return Status::stale;
        if (runs_.contains(id))
            return Status::duplicate_run;
        if (active_ || pending_)
            return Status::busy;
        active_ = &runs_.try_emplace(transfer::move(id)).first->second;
        return Status::ok;
    }
    [[nodiscard]] RunReceipt read_run(std::string_view id) const {
        if (!on_owner())
            return {Status::wrong_owner, {}};
        auto it = runs_.find(id);
        if (it == runs_.end())
            return {Status::stale, {}};
        return {Status::ok, it->second.view()};
    }
    [[nodiscard]] Status ready_run(std::string_view id, std::string candidate) noexcept {
        if (!on_owner())
            return Status::wrong_owner;
        auto* run = find(id);
        if (!run)
            return Status::stale;
        if (run != active_)
            return Status::terminal_run;
        if (!run->machine.dispatch<RunMachine::Event::MarkReady>())
            return Status::candidate_conflict;
        run->candidate_id.assign(transfer::move(candidate));
        return Status::ok;
    }
    [[nodiscard]] Status close_run(std::string_view id, bool cancelled) noexcept {
        if (!on_owner())
            return Status::wrong_owner;
        auto* run = find(id);
        if (!run)
            return Status::stale;
        if (run != active_)
            return Status::terminal_run;
        bool accepted = cancelled ? run->machine.dispatch<RunMachine::Event::Cancel>()
                                  : run->machine.dispatch<RunMachine::Event::Fail>();
        if (!accepted)
            return Status::invalid;
        active_ = nullptr;
        return Status::ok;
    }
    [[nodiscard]] PrepareReceipt prepare(Change kind, OwnerStamp const* expected, OwnerStamp next,
                                         std::string_view run_id,
                                         std::string_view candidate_id) noexcept {
        if (!on_owner())
            return {Status::wrong_owner, {}};
        if (!valid(&current_))
            return {Status::invalid, {}};
        if (txn_.state() != CutTxn::State::Idle)
            return {Status::busy, {}};
        if (!current_.matches(expected))
            return {Status::stale, {}};
        if (!valid_change(kind, &current_, &next))
            return {Status::invalid, {}};
        RunRecord* run = nullptr;
        if (kind == Change::install) {
            run = find(run_id);
            if (!run)
                return {Status::stale, {}};
            if (run != active_)
                return {Status::terminal_run, {}};
            if (run->machine.phase() != RunPhase::ready)
                return {Status::invalid, {}};
            if (run->candidate_id != candidate_id)
                return {Status::candidate_conflict, {}};
        } else if (active_ && kind != Change::reset) {
            return {Status::busy, {}};
        }
        if (!next_ticket_)
            return {Status::exhausted, {}};
        Ticket ticket{next_ticket_};
        // Moves into the reserved slot do not allocate. The guarded metadata
        // prepare never runs an external effect or reenters the machine.
        pending_.emplace(Pending{ticket, transfer::move(next), kind, run});
        if (!txn_.dispatch<CutTxn::Event::Prepare>()) {
            pending_.reset();
            return {Status::invalid, {}};
        }
        ++next_ticket_;
        return {Status::ok, ticket};
    }
    [[nodiscard]] PrepareReceipt prepare(Change kind, OwnerStamp const* expected,
                                         OwnerStamp next) noexcept {
        return prepare(transfer::move(kind), expected, transfer::move(next), {}, {});
    }

    [[nodiscard]] PrepareReceipt prepare(Change kind, OwnerStamp const* expected, OwnerStamp next,
                                         std::string_view run_id) noexcept {
        return prepare(transfer::move(kind), expected, transfer::move(next), run_id, {});
    }

    [[nodiscard]] Status check_publish(Ticket ticket) const noexcept {
        if (!on_owner())
            return Status::wrong_owner;
        if (!pending_ || pending_->ticket != ticket || txn_.state() != CutTxn::State::Prepared)
            return Status::wrong_ticket;
        if (pending_->kind == Change::install &&
            (pending_->install_run != active_ || active_->machine.phase() != RunPhase::ready))
            return Status::terminal_run;
        return Status::ok;
    }
    [[nodiscard]] PublishReceipt publish(Ticket ticket) noexcept {
        auto status = check_publish(ticket);
        if (status != Status::ok)
            return {status, {}};
        std::optional<RunView> reset_run;
        // No external effects, allocation or reentry between the checked
        // generated transitions and publication of the metadata.
        if (pending_->kind == Change::install) {
            auto* run = &*active_;
            if (!run->machine.dispatch<RunMachine::Event::Commit>())
                return {Status::invalid, {}};
            run->committed_revision = pending_->next.revision;
            active_ = nullptr;
        } else if (pending_->kind == Change::reset) {
            if (active_) {
                if (!active_->machine.dispatch<RunMachine::Event::Cancel>())
                    return {Status::invalid, {}};
                reset_run.emplace(
                    RunView{active_->machine.phase(), std::exchange(active_->candidate_id, {}), 0});
                active_ = nullptr;
            }
            runs_.clear();
        }
        // check_publish established Prepared and the rulebook permits Publish.
        if (!txn_.dispatch<CutTxn::Event::Publish>())
            return {Status::invalid, {}};
        current_.replace(std::exchange(pending_->next, {}));
        pending_.reset();
        return {Status::ok, transfer::move(reset_run)};
    }
    [[nodiscard]] Status abort(Ticket ticket) noexcept {
        if (!on_owner())
            return Status::wrong_owner;
        if (!pending_ || pending_->ticket != ticket || txn_.state() != CutTxn::State::Prepared)
            return Status::wrong_ticket;
        if (!txn_.dispatch<CutTxn::Event::Abort>())
            return Status::invalid;
        pending_.reset();
        return Status::ok;
    }
};
static_assert(std::is_nothrow_move_constructible_v<OwnerStamp>);
static_assert(std::is_nothrow_move_assignable_v<OwnerStamp>);
} // namespace pal::native_v1::history
