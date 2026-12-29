#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "cache_notice_projection.hpp"
#include "cache_hot_cancel.hpp"
#include "compact_proposal_draft.hpp"
#include "pal_native/resident.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <pal_native/thread_affinity.hpp>
#include <utility>
#define SM_DEF "cache_paid_deadline_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap::cache_paid {
struct Machine final : jacquard::CachePaidDeadlinePhase::Machine<Machine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Machine::validate_rulebook());

// A single deadline owns its one admitted timer, action and independent
// cancellation intent until all admitted receipts join. A new plan may
// only be admitted after the old one has joined. No provider input here.
class Owner final {
  public:
    using Plan = model::keepalive::DeadlinePlan;
    using Receipt = model::PaidHeartbeatReceipt;
    using Done = std::function<void(std::optional<Receipt>)>;
    using CancelDone = std::function<void(std::optional<model::PaidHeartbeatCancelReceipt>)>;
    using TimerPort = std::function<CacheTimerAdmission(std::uint64_t, ReceiptSink<TimerReceipt>)>;
    using CancelTimer = std::function<bool(std::uint64_t)>;
    using Run = std::function<Enqueue(model::PaidHeartbeat, Done)>;
    using Cancel = std::function<Enqueue(model::PaidHeartbeatCancel, CancelDone)>;
    using Report = std::function<void(std::string)>;
    struct HotReceipt {
        CacheHotOutcome outcome;
        bool cancelled, clean;
        std::optional<CompactProposalDraft> proposal;
    };
    using HotDone = std::function<void(std::optional<HotReceipt>)>;
    using HotRun = std::function<Enqueue(model::budget::PaidHotCompact, HotDone)>;
    using HotCancel = std::function<DialogueHotCancel(model::budget::PaidHotCompact)>;
    struct Joined {
        Plan plan;
        bool retired;
        std::optional<Receipt> outcome; // absent means no confirmed outcome
        bool action_admitted;
        std::optional<HotReceipt> hot;
    };

  private:
    using S = Machine::State;
    using E = Machine::Event;
    struct Entry {
        Machine phase;
        Plan plan;
        std::optional<std::uint64_t> timer;
        std::uint64_t last_timer = 0;
        double armed_at = 0.;
        bool retired = false, action_admitted = false, timer_cancelled = false;
        bool cancel_admitted = false, cancel_decided = false;
        std::optional<Receipt> outcome;
        std::optional<HotReceipt> hot;
        explicit Entry(Plan value) : plan(transfer::move(value)) {}
    };
    TimerPort schedule_;
    CancelTimer cancel_timer_;
    Run run_;
    Cancel cancel_;
    HotRun hot_run_;
    HotCancel hot_cancel_;
    Report report_;
    const ThreadAffinity owner_{};
    std::optional<Entry> entry_;
    std::optional<TimerReceipt> timer_receipt_;
    std::optional<std::optional<Receipt>> action_receipt_;
    std::optional<std::optional<HotReceipt>> hot_receipt_;
    std::optional<std::optional<model::PaidHeartbeatCancelReceipt>> cancel_receipt_;
    std::uint64_t generation_ = 0;
    bool clean_ = true;
    bool on_owner() const noexcept {
        return owner_.here();
    }
    static double now() noexcept {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    void warn(std::string text, bool unresolved) {
        if (unresolved)
            clean_ = false;
        if (report_)
            report_(transfer::move(text));
    }
    template <E Event> void advance() noexcept {
        if (!entry_->phase.dispatch<Event>())
            std::terminate();
    }
    bool arm(double when) {
        const auto current = now();
        if (!std::isfinite(when) || when >= entry_->plan.expires_at ||
            current >= entry_->plan.expires_at)
            return false;
        const auto delay = std::ceil(std::max(0., when - current) * 1000.);
        if (!std::isfinite(delay) || delay >= std::ldexp(1., 64))
            return false;
        auto offered = schedule_(
            static_cast<std::uint64_t>(delay),
            ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerReceipt>{
                [this, generation = generation_](TimerReceipt receipt) noexcept {
                    if (!on_owner() || generation != generation_ || !entry_ || timer_receipt_)
                        return ReceiptDelivery::refused;
                    timer_receipt_.emplace(receipt);
                    return ReceiptDelivery::delivered;
                }});
        if (offered.outcome != Enqueue::queued || !offered.identity)
            return false;
        entry_->timer.emplace(offered.identity);
        entry_->armed_at = when;
        if (offered.identity <= entry_->last_timer) {
            warn("Paid cache timer identity reused.", true);
            retire();
            return false;
        }
        entry_->last_timer = offered.identity;
        return true;
    }
    void timer_join() {
        if (!timer_receipt_)
            return;
        auto receipt = *std::exchange(timer_receipt_, {});
        if (!entry_ || entry_->timer != receipt.identity) {
            warn("Paid cache timer receipt mismatch.", true);
            return;
        }
        entry_->timer.reset();
        if (entry_->phase.state() == S::Closed)
            return;
        if (entry_->phase.state() != S::Armed) {
            warn("Paid cache timer receipt out of phase.", true);
            return;
        }
        const auto current = now();
        if (receipt.disposition != TimerDisposition::due || current >= entry_->plan.expires_at)
            return retire();
        if (current < entry_->armed_at) {
            warn("Paid cache timer arrived before deadline.", false);
            return retire();
        }
        advance<E::Due>();
    }
    void retry() {
        if (!entry_ || entry_->phase.state() != S::Due)
            return;
        const auto current = now();
        const auto when = std::min(current + 4.999, entry_->plan.expires_at - .001);
        if (when <= current || !arm(when))
            return retire();
        advance<E::Retry>();
    }
    void action_join() {
        if (hot_receipt_) {
            auto receipt = std::exchange(hot_receipt_, {}).value();
            if (!entry_ || entry_->plan.action != model::keepalive::Decision::compact ||
                (entry_->phase.state() != S::Running && entry_->phase.state() != S::Retiring)) {
                warn("Paid hot Compact receipt out of phase.", true);
                return;
            }
            if (!receipt || !receipt->clean)
                warn("Paid hot Compact cleanup or publication unconfirmed.", true);
            if (receipt)
                entry_->hot.emplace(transfer::move(receipt).value());
            else
                entry_->hot.reset();
            advance<E::Finish>();
            return;
        }
        if (!action_receipt_)
            return;
        auto result = std::exchange(action_receipt_, {}).value();
        if (!entry_ ||
            (entry_->phase.state() != S::Running && entry_->phase.state() != S::Retiring)) {
            warn("Paid cache action receipt out of phase.", true);
            return;
        }
        if (!result)
            warn("Paid cache action receipt unconfirmed.", true);
        else if (result->physical_cleanup || result->carrier_cleanup)
            warn("Paid cache action cleanup unconfirmed.", true);
        if (result)
            entry_->outcome.emplace(transfer::move(result).value());
        else
            entry_->outcome.reset();
        advance<E::Finish>();
    }
    void cancel_join() {
        if (!cancel_receipt_)
            return;
        auto receipt = std::exchange(cancel_receipt_, {}).value();
        if (!entry_ || !entry_->cancel_admitted) {
            warn("Paid cache cancellation receipt mismatch.", true);
            return;
        }
        entry_->cancel_admitted = false;
        entry_->cancel_decided = true;
        if (!receipt)
            warn("Paid cache cancellation intent unconfirmed.", true);
        // A negative intent receipt can mean that the action already joined.
        // The physical action receipt, not the intent, is authoritative.
    }
    void launch() {
        Enqueue result;
        if (entry_->plan.action == model::keepalive::Decision::compact) {
            result = hot_run_({entry_->plan.key, entry_->plan.expires_at},
                              [this, generation = generation_](std::optional<HotReceipt> receipt) {
                                  if (!on_owner())
                                      return;
                                  if (generation != generation_ || !entry_ || hot_receipt_)
                                      return warn("Paid hot Compact receipt mismatch.", true);
                                  hot_receipt_.emplace(transfer::move(receipt));
                              });
        } else
            result = run_({entry_->plan.key, entry_->plan.expires_at},
                          [this, generation = generation_](std::optional<Receipt> receipt) {
                              if (!on_owner())
                                  return;
                              if (generation != generation_ || !entry_ || action_receipt_)
                                  return warn("Paid cache action receipt mismatch.", true);
                              action_receipt_.emplace(transfer::move(receipt));
                          });
        if (result == Enqueue::full)
            return retry();
        if (result != Enqueue::queued) {
            warn("Paid cache action admission refused.", false);
            return retire();
        }
        entry_->action_admitted = true;
        advance<E::Start>();
    }
    void cancel_action() {
        if (entry_->cancel_admitted || entry_->cancel_decided)
            return;
        if (entry_->plan.action == model::keepalive::Decision::compact) {
            auto receipt = hot_cancel_({entry_->plan.key, entry_->plan.expires_at});
            entry_->cancel_decided = true;
            if (receipt == DialogueHotCancel::wrong_owner)
                warn("Paid hot Compact cancellation refused by owner.", true);
            // A late or stale intent never discards the actual durable result.
            return;
        }
        auto result = cancel_(
            {entry_->plan.key}, [this, generation = generation_](
                                    std::optional<model::PaidHeartbeatCancelReceipt> receipt) {
                if (!on_owner())
                    return;
                if (generation != generation_ || !entry_ || cancel_receipt_)
                    return warn("Paid cache cancellation receipt mismatch.", true);
                cancel_receipt_.emplace(transfer::move(receipt));
            });
        if (result == Enqueue::full)
            return;
        if (result == Enqueue::queued)
            entry_->cancel_admitted = true;
        else {
            entry_->cancel_decided = true;
            warn("Paid cache cancellation intent refused.", false);
        }
    }

  public:
    Owner(TimerPort schedule, CancelTimer cancel_timer, Run run, Cancel cancel, Report report,
          HotRun hot_run, HotCancel hot_cancel)
        : schedule_(transfer::move(schedule)), cancel_timer_(transfer::move(cancel_timer)),
          run_(transfer::move(run)), cancel_(transfer::move(cancel)),
          hot_run_(transfer::move(hot_run)), hot_cancel_(transfer::move(hot_cancel)),
          report_(transfer::move(report)) {}
    Owner(TimerPort schedule, CancelTimer cancel_timer, Run run, Cancel cancel, Report report)
        : Owner(transfer::move(schedule), transfer::move(cancel_timer), transfer::move(run),
                transfer::move(cancel), transfer::move(report), {}, {}) {}

    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    bool open(Plan plan) {
        const auto current = now();
        if (!on_owner() || entry_ || !schedule_ || !cancel_timer_ ||
            (plan.action == model::keepalive::Decision::heartbeat ? (!run_ || !cancel_)
             : plan.action == model::keepalive::Decision::compact ? (!hot_run_ || !hot_cancel_)
                                                                  : true) ||
            !plan.key.account || !plan.key.carrier || plan.key.turn.empty() ||
            !plan.key.anchor.catalogue || plan.key.anchor.scope.empty() ||
            plan.key.anchor.epoch.empty() || plan.key.anchor.binding.empty() ||
            plan.key.anchor.endpoint.empty() || !plan.target || !std::isfinite(plan.notice_at) ||
            plan.notice_at < 0. || !std::isfinite(plan.expires_at) || plan.expires_at <= current ||
            plan.notice_at >= plan.expires_at)
            return false;
        if (generation_ == std::numeric_limits<std::uint64_t>::max())
            return false;
        ++generation_;
        entry_.emplace(transfer::move(plan));
        if (!arm(entry_->plan.notice_at)) {
            retire();
            warn("Paid cache deadline timer refused.", false);
            return false;
        }
        return true;
    }
    bool busy() const noexcept {
        return entry_.has_value();
    }
    bool observing() const noexcept {
        return entry_ && (entry_->phase.state() == S::Running ||
                          entry_->phase.state() == S::Retiring || entry_->cancel_admitted);
    }
    bool clean() const noexcept {
        return clean_;
    }
    void retire() noexcept {
        if (!on_owner() || !entry_)
            return;
        entry_->retired = true;
        auto state = entry_->phase.state();
        if (state != S::Closed && state != S::Retiring)
            advance<E::Retire>();
    }
    // Demand is stronger than idle: it retires the old anchor rather than
    // granting a renewal between the pending user message and its turn.
    void pump(bool idle, bool demand) {
        if (!on_owner() || !entry_)
            return;
        if (demand)
            retire();
        timer_join();
        action_join();
        cancel_join();
        auto state = entry_->phase.state();
        if (state == S::Closed && entry_->timer && !entry_->timer_cancelled) {
            entry_->timer_cancelled = true;
            (void)cancel_timer_(*entry_->timer);
        }
        if (state == S::Retiring)
            cancel_action();
        if (state == S::Due) {
            if (now() >= entry_->plan.expires_at)
                return retire();
            if (idle)
                launch(); // Model revalidates the exact due plan before admission.
            else
                retry();
        }
    }
    void pump(bool idle) {
        return pump(idle, false);
    }

    std::optional<Joined> take_joined() {
        if (!on_owner() || !entry_ || entry_->phase.state() != S::Closed || entry_->timer ||
            entry_->cancel_admitted || timer_receipt_ || action_receipt_ || hot_receipt_ ||
            cancel_receipt_)
            return {};
        Joined result{std::exchange(entry_->plan, {}), entry_->retired,
                      std::exchange(entry_->outcome, {}), entry_->action_admitted,
                      std::exchange(entry_->hot, {})};
        entry_.reset();
        return result;
    }
};
}
