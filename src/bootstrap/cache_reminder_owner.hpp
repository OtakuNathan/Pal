#pragma once
#include "../include/pal_native/transfer.hpp"
#include "cache_notice_lifetime.hpp"
#include "cache_notice_projection.hpp"
#include "cache_paid_deadline_owner.hpp"
#include "../channel/user_route.hpp"
#include "pal_native/model_host_values.hpp"
#include <pal_native/thread_affinity.hpp>
#include <array>
#include <chrono>
#include <limits>
#include <deque>
#include <set>
#include <openssl/rand.h>

namespace pal::native_v1::bootstrap::cache_notice {
// Composition of the generated per-notice Lifetime and the existing
// Resident timer owner. Only the human channel pump consumes receipts.
class Owner final {
  public:
    using TimerPort = std::function<CacheTimerAdmission(std::uint64_t, ReceiptSink<TimerReceipt>)>;
    using CancelPort = std::function<bool(std::uint64_t)>;
    using Observation = model::HostCacheConfigurationObservation;
    using Observe = std::function<Enqueue(std::function<void(std::optional<Observation>)>)>;
    using Present = std::function<CacheNoticeSubmission(channel::UserRoute, CacheNoticeProjection,
                                                        std::function<void(bool)>)>;
    using Report = std::function<void(std::string)>;
    using HotPresent = std::function<CacheNoticeSubmission(channel::UserRoute, CacheHotResult,
                                                           std::optional<CompactProposalDraft>,
                                                           std::function<void(bool)>)>;

  private:
    using S = Machine::State;
    struct Entry {
        channel::UserRoute route;
        model::reminder::DeadlinePlan plan;
        CacheNoticeCard card;
        std::unique_ptr<Lifetime> life;
    };
    struct Probe {
        std::uint64_t revision;
        bool initial;
        channel::UserRoute route;
    };
    struct PhysicalReceipt {
        std::uint64_t ticket;
        bool withdrawal, confirmed;
    };
    TimerPort schedule_;
    CancelPort cancel_;
    Observe observe_;
    Present present_;
    Report report_;
    HotPresent hot_present_;
    const ThreadAffinity owner_{};
    std::optional<channel::UserRoute> latest_;
    std::string latest_turn_;
    bool latest_hot_capable_ = false;
    std::optional<cache_paid::Owner> paid_;
    std::optional<channel::UserRoute> paid_route_;
    std::optional<std::string> hot_publication_;
    std::optional<bool> hot_receipt_;
    struct FailedRenewal {
        model::reminder::DeadlineKey key;
        double expires_at;
        CacheNoticeFallback reason;
    };
    std::optional<FailedRenewal> failed_renewal_;
    std::optional<Entry> entry_;
    std::optional<Probe> query_;
    std::optional<std::optional<Observation>> query_receipt_;
    std::deque<TimerReceipt> timers_;
    std::deque<PhysicalReceipt> physical_;
    std::set<std::uint64_t> orphan_, cancelling_;
    std::uint64_t revision_ = 1, next_physical_ = 1;
    bool requested_ = false, stopping_ = false, clean_ = true;
    bool on_owner() const noexcept {
        return owner_.here();
    }
    static double now() noexcept {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    static std::optional<std::string> token() {
        std::array<unsigned char, 16> bytes{};
        if (RAND_bytes(bytes.data(), bytes.size()) != 1)
            return {};
        constexpr char hex[] = "0123456789abcdef";
        std::string value;
        value.reserve(32);
        for (auto byte : bytes) {
            value += hex[byte >> 4];
            value += hex[byte & 15];
        }
        return value;
    }
    void warn(std::string text, bool unresolved) {
        if (unresolved)
            clean_ = false;
        if (report_)
            report_(transfer::move(text));
    }
    void warn(std::string text) {
        return warn(transfer::move(text), false);
    }

    std::optional<std::uint64_t> offer(double at) {
        const auto delay = std::ceil(std::max(0., at - now()) * 1000.);
        if (!std::isfinite(delay) || delay >= std::ldexp(1., 64))
            return {};
        auto result = schedule_(static_cast<std::uint64_t>(delay),
                                ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerReceipt>{
                                    [this](TimerReceipt receipt) noexcept {
                                        // The kernel callback only transfers its exact receipt.
                                        if (!on_owner())
                                            return ReceiptDelivery::refused;
                                        timers_.push_back(receipt);
                                        return ReceiptDelivery::delivered;
                                    }});
        if (result.outcome != Enqueue::queued || !result.identity)
            return {};
        return result.identity;
    }
    void cancel(std::uint64_t id) {
        if (cancelling_.insert(id).second)
            (void)cancel_(id); // may already have queued its terminal receipt
    }
    void orphan(std::uint64_t id) {
        orphan_.insert(id);
        cancel(id);
    }
    void retire() {
        if (entry_)
            (void)entry_->life->retire();
    }
    void invalidate(bool forget) {
        if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
            stopping_ = true;
            warn("Cache reminder generation exhausted.", true);
        } else
            ++revision_;
        if (forget) {
            latest_.reset();
            latest_turn_.clear();
            latest_hot_capable_ = false;
        }
        if (paid_)
            paid_->retire();
        failed_renewal_.reset();
        requested_ = !forget && latest_.has_value() && !stopping_;
        retire();
    }
    static std::optional<CacheNoticeFallback>
    notice_policy(model::cache_configuration::Mode mode,
                  std::optional<model::keepalive::DeadlineResult> paid) noexcept {
        if (mode == model::cache_configuration::Mode::reminder)
            return CacheNoticeFallback::none;
        if (!paid)
            return {};
        auto* refusal = std::get_if<model::keepalive::DeadlineRefusal>(&*paid);
        if (!refusal)
            return {};
        using R = model::keepalive::DeadlineRefusal;
        // A missing/ineligible account is distinct from absent evidence,
        // a pending economic action, or an unavailable Model owner.
        if (*refusal == R::absent || *refusal == R::stale || *refusal == R::expired ||
            *refusal == R::insufficient_context)
            return CacheNoticeFallback::no_eligible_keepalive_anchor;
        return {};
    }
    void open(channel::UserRoute route, model::reminder::DeadlinePlan plan,
              CacheNoticeFallback fallback) {
        // Estimated human reminders never authorize automatic paid actions.
        if (plan.expires_at - now() < 1.)
            return;
        if (!next_physical_ || next_physical_ == std::numeric_limits<std::uint64_t>::max()) {
            warn("Cache reminder physical identity exhausted.", true);
            return;
        }
        auto id = token(), compact = token(), dismiss = token(), disable = token();
        if (!id || !compact || !dismiss || !disable || *compact == *dismiss ||
            *compact == *disable || *dismiss == *disable) {
            warn("Cache reminder identity unavailable.");
            return;
        }
        CacheNoticeCard card{"cache_warm_" + *id,
                             transfer::move(compact).value(),
                             transfer::move(dismiss).value(),
                             transfer::move(disable).value(),
                             plan.context_tokens,
                             1,
                             fallback};
        auto expiry = offer(plan.expires_at);
        if (!expiry) {
            warn("Cache reminder expiry timer refused.");
            return;
        }
        auto notice = offer(plan.notice_at);
        if (!notice) {
            orphan(*expiry);
            warn("Cache reminder notice timer refused.");
            return;
        }
        auto admitted =
            Lifetime::admit({route.scope, card.identity}, plan, {*notice, *expiry}, now());
        if (!std::holds_alternative<std::unique_ptr<Lifetime>>(admitted)) {
            orphan(*notice);
            orphan(*expiry);
            warn("Cache reminder lifetime refused.");
            return;
        }
        entry_.emplace(Entry{transfer::move(route), transfer::move(plan), transfer::move(card),
                             std::get<std::unique_ptr<Lifetime>>(transfer::move(admitted))});
    }
    void retry() {
        if (!entry_ || entry_->life->state() != S::Due)
            return;
        const double current = now();
        const double retry_at = std::min(current + 4.999, entry_->plan.expires_at - .001);
        if (retry_at <= current) {
            retire();
            return;
        }
        auto timer = offer(retry_at);
        if (!timer) {
            retire();
            warn("Cache reminder retry timer refused.");
            return;
        }
        if (entry_->life->retry(*timer, retry_at, current) != Code::ok) {
            orphan(*timer);
            retire();
        }
    }
    void request(Probe probe) {
        query_.emplace(transfer::move(probe));
        auto result = observe_([this](std::optional<Observation> observed) {
            if (on_owner() && query_ && !query_receipt_)
                query_receipt_.emplace(transfer::move(observed));
            else
                warn("Cache reminder observation receipt mismatch.", true);
        });
        if (result != Enqueue::queued) {
            const bool initial = query_->initial;
            query_.reset();
            if (initial) {
                requested_ = result == Enqueue::full && latest_.has_value();
                if (!requested_) {
                    failed_renewal_.reset();
                    if (!stopping_)
                        warn("Cache reminder observation admission refused.");
                }
            } else
                retry();
        }
    }
    void physical(PhysicalReceipt receipt) {
        if (!entry_) {
            warn("Cache reminder physical receipt has no owner.", true);
            return;
        }
        auto code = receipt.withdrawal
                        ? entry_->life->settle_withdrawal(receipt.ticket, receipt.confirmed)
                        : entry_->life->settle_delivery(
                              receipt.ticket,
                              receipt.confirmed ? Delivery::delivered : Delivery::uncertain, now());
        if (code != Code::ok)
            warn("Cache reminder physical receipt mismatch.", true);
    }
    std::optional<std::uint64_t> physical_ticket() {
        if (!next_physical_)
            return {};
        return next_physical_++;
    }
    void show(model::reminder::DeadlinePlan fresh) {
        if (!entry_ || entry_->life->state() != S::Due)
            return;
        auto ticket = physical_ticket();
        const auto current = now();
        const auto remaining =
            std::ceil(std::min(entry_->plan.expires_at, fresh.expires_at) - current);
        if (!ticket || remaining <= 0. || remaining >= std::ldexp(1., 64) ||
            entry_->life->deliver(*ticket,
                                  {std::exchange(fresh.key, {}), fresh.mode, fresh.expires_at},
                                  current) != Code::ok) {
            retire();
            return;
        }
        entry_->card.remaining_seconds = static_cast<std::uint64_t>(remaining);
        auto admitted =
            present_(entry_->route, entry_->card, [this, ticket = *ticket](bool confirmed) {
                physical_.push_back({ticket, false, confirmed});
            });
        if (admitted != CacheNoticeSubmission::accepted)
            (void)entry_->life->settle_delivery(
                *ticket,
                admitted == CacheNoticeSubmission::absent ? Delivery::absent : Delivery::uncertain,
                now());
    }
    void withdraw() {
        if (!entry_ || entry_->life->state() != S::WithdrawalNeeded)
            return;
        auto ticket = physical_ticket();
        if (!ticket || entry_->life->withdraw(*ticket) != Code::ok) {
            warn("Cache reminder withdrawal identity exhausted.", true);
            // No further physical identity is available; retain the unresolved owner.
            return;
        }
        auto admitted = present_(entry_->route, CacheNoticeWithdraw{entry_->card.identity},
                                 [this, ticket = *ticket](bool confirmed) {
                                     physical_.push_back({ticket, true, confirmed});
                                 });
        if (admitted != CacheNoticeSubmission::accepted)
            (void)entry_->life->settle_withdrawal(*ticket, false);
    }
    void joined_query(bool idle) {
        if (!query_receipt_ || !query_)
            return;
        auto receipt = std::exchange(query_receipt_, {}).value();
        auto request = std::exchange(query_, {}).value();
        if (stopping_ || request.revision != revision_)
            return;
        if (!receipt || !receipt->configuration.storage || !receipt->reminder ||
            receipt->reminder->code != model::HostCatalogCode::ok) {
            warn("Cache reminder observation unavailable.");
            if (request.initial)
                failed_renewal_.reset();
            else
                retire();
            return;
        }
        auto* fresh = receipt && receipt->deadline
                          ? std::get_if<model::reminder::DeadlinePlan>(&*receipt->deadline)
                          : nullptr;
        if (request.initial && failed_renewal_) {
            // Failure of one exact, physically joined payment is not authority
            // to retry it, nor to move an estimated reminder to a new epoch.
            auto failure = std::exchange(failed_renewal_, {});
            auto policy =
                fresh ? notice_policy(fresh->mode, std::exchange(receipt->paid_deadline, {}))
                      : std::nullopt;
            if (!fresh || fresh->key != failure->key ||
                policy != CacheNoticeFallback::no_eligible_keepalive_anchor)
                return;
            fresh->expires_at = std::min(fresh->expires_at, failure->expires_at);
            fresh->notice_at = now();
            if (fresh->expires_at - fresh->notice_at < 1.)
                return;
            if (idle && !entry_)
                open(transfer::move(request).route,
                     std::get<model::reminder::DeadlinePlan>(
                         transfer::move(receipt).value().deadline.value()),
                     failure->reason);
            else if (!entry_) {
                failed_renewal_.emplace(transfer::move(failure).value());
                requested_ = true;
            }
            return;
        }
        if (request.initial && fresh &&
            fresh->mode == model::cache_configuration::Mode::keep_alive && receipt->paid_deadline) {
            if (auto* paid =
                    std::get_if<model::keepalive::DeadlinePlan>(&*receipt->paid_deadline)) {
                if (!idle) {
                    requested_ = true;
                    return;
                }
                if (paid->key.anchor != fresh->key || latest_turn_.empty() ||
                    paid->key.turn != latest_turn_) {
                    warn("Paid cache deadline identity mismatch.");
                    return;
                }
                if (paid->action == model::keepalive::Decision::compact && !latest_hot_capable_)
                    return warn(
                        "Paid hot Compact requires an explicitly admitted physical result capability.");
                if (!paid_ ||
                    (paid->action == model::keepalive::Decision::compact && !hot_present_))
                    return warn("Paid cache deadline admission refused.");
                auto opened = paid_->open(std::get<model::keepalive::DeadlinePlan>(
                    transfer::move(receipt).value().paid_deadline.value()));
                if (paid_->busy())
                    paid_route_.emplace(transfer::move(request).route);
                if (!opened)
                    warn("Paid cache deadline admission refused.");
                return;
            }
        }
        auto policy = fresh ? notice_policy(fresh->mode, std::exchange(receipt->paid_deadline, {}))
                            : std::nullopt;
        if (request.initial) {
            if (fresh && policy && idle && !entry_)
                open(transfer::move(request).route,
                     std::get<model::reminder::DeadlinePlan>(
                         transfer::move(receipt).value().deadline.value()),
                     *policy);
            else if (fresh && policy && !entry_)
                requested_ = true;
            return;
        }
        if (!entry_ || entry_->life->state() != S::Due)
            return;
        const auto reason = entry_->card.fallback;
        const bool failed_renewal = reason == CacheNoticeFallback::renewal_not_confirmed ||
                                    reason == CacheNoticeFallback::reasoning_removed;
        if (!fresh || !policy ||
            *policy !=
                (failed_renewal ? CacheNoticeFallback::no_eligible_keepalive_anchor : reason)) {
            retire();
            return;
        }
        if (!idle) {
            retry();
            return;
        }
        show(std::get<model::reminder::DeadlinePlan>(
            transfer::move(receipt).value().deadline.value()));
    }
    void timer(TimerReceipt receipt) {
        cancelling_.erase(receipt.identity);
        if (orphan_.erase(receipt.identity))
            return;
        if (!entry_) {
            warn("Cache reminder timer has no owner.", true);
            return;
        }
        auto code = entry_->life->timer(receipt, now());
        if (code != Code::ok)
            warn("Cache reminder timer receipt refused.",
                 code == Code::stale || code == Code::wrong_phase);
    }
    void cleanup() {
        if (!entry_)
            return;
        auto state = entry_->life->state();
        if (state == S::Closed || state == S::RetiringDelivery || state == S::WithdrawalNeeded ||
            state == S::Withdrawing) {
            auto pending = entry_->life->pending_timers();
            if (pending->notice)
                cancel(*pending->notice);
            if (pending->expiry)
                cancel(*pending->expiry);
        }
        withdraw();
        if (entry_->life->joined()) {
            if (entry_->life->withdrawal_unconfirmed() == true)
                warn("Cache reminder physical withdrawal unconfirmed.", true);
            entry_.reset();
        }
    }

    void publish_hot(channel::UserRoute route, cache_paid::Owner::Joined joined) {
        auto receipt = std::exchange(joined.hot, {});
        auto current = latest_ && *latest_ == route && latest_turn_ == joined.plan.key.turn;
        // A cancelled action never manufactures a successful Compact. A
        // late demand cannot hide an already durable commit.
        if (receipt && receipt->cancelled)
            return;
        auto outcome = receipt                  ? receipt->outcome
                       : joined.action_admitted ? CacheHotOutcome::failed
                                                : CacheHotOutcome::unavailable;
        if (outcome != CacheHotOutcome::compacted && (!current || stopping_))
            return;
        if (current)
            invalidate(true);
        auto id = token();
        if (!id || !hot_present_ || hot_publication_)
            return warn("Paid hot Compact result admission unavailable.", true);
        hot_publication_.emplace("cache_warm_" + *id);
        auto admitted =
            hot_present_(transfer::move(route), CacheHotResult{*hot_publication_, outcome, {}},
                         receipt ? transfer::move(receipt).value().proposal : std::nullopt,
                         [this, id = *hot_publication_](bool confirmed) {
                             if (!on_owner())
                                 return;
                             if (hot_publication_ != id || hot_receipt_)
                                 return warn("Paid hot Compact result receipt mismatch.", true);
                             hot_receipt_.emplace(confirmed);
                         });
        if (admitted != CacheNoticeSubmission::accepted) {
            hot_publication_.reset();
            warn("Paid hot Compact result not confirmed.", true);
        }
    }

  public:
    Owner(TimerPort schedule, CancelPort cancel, Observe observe, Present present, Report report,
          cache_paid::Owner::Run run, cache_paid::Owner::Cancel cancel_paid,
          cache_paid::Owner::HotRun hot_run, cache_paid::Owner::HotCancel hot_cancel,
          HotPresent hot_present)
        : schedule_(transfer::move(schedule)), cancel_(transfer::move(cancel)),
          observe_(transfer::move(observe)), present_(transfer::move(present)),
          report_(transfer::move(report)), hot_present_(transfer::move(hot_present)) {
        if (run && cancel_paid)
            paid_.emplace(schedule_, cancel_, transfer::move(run), transfer::move(cancel_paid),
                          report_, transfer::move(hot_run), transfer::move(hot_cancel));
    }
    Owner(TimerPort schedule, CancelPort cancel, Observe observe, Present present, Report report)
        : Owner(transfer::move(schedule), transfer::move(cancel), transfer::move(observe),
                transfer::move(present), transfer::move(report), {}, {}, {}, {}, {}) {}

    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    bool observing() const noexcept {
        return query_.has_value() || hot_publication_.has_value() || (paid_ && paid_->observing());
    }
    bool stopping() const noexcept {
        return stopping_;
    }
    bool drained() const noexcept {
        return stopping_ && (!paid_ || !paid_->busy()) && !paid_route_ && !hot_publication_ &&
               !hot_receipt_ && !entry_ && !query_ && !query_receipt_ && orphan_.empty() &&
               cancelling_.empty() && timers_.empty() && physical_.empty();
    }
    bool clean() const noexcept {
        return clean_ && (!paid_ || paid_->clean());
    }
    void activity() {
        if (on_owner() && !stopping_)
            invalidate(true);
    }
    void settled(channel::UserRoute route, std::string turn, bool hot_capable) {
        if (!on_owner() || stopping_)
            return;
        invalidate(true);
        latest_.emplace(transfer::move(route));
        latest_turn_.assign(transfer::move(turn));
        latest_hot_capable_ = hot_capable;
        requested_ = true;
    }
    void settled(channel::UserRoute route) {
        return settled(transfer::move(route), {}, false);
    }

    void changed(model::cache_configuration::View previous,
                 model::cache_configuration::View current) {
        // Lead/minimum-only changes are rechecked at the existing deadline.
        // Legacy re-arms on policy change or disable/enable, not every write.
        if (on_owner() && !stopping_ &&
            (!current.enabled || !previous.enabled || previous.mode != current.mode))
            invalidate(false);
    }
    void stop() {
        if (!on_owner() || stopping_)
            return;
        stopping_ = true;
        invalidate(true);
    }
    void pump(bool idle, bool demand) {
        if (!on_owner())
            return;
        if (hot_receipt_) {
            if (!*hot_receipt_)
                warn("Paid hot Compact result physical publication unconfirmed.", true);
            hot_receipt_.reset();
            hot_publication_.reset();
        }
        if (paid_ && paid_->busy()) {
            if (demand && latest_)
                invalidate(true);
            paid_->pump(idle && !stopping_, demand || stopping_);
            if (auto joined = paid_->take_joined()) {
                auto route = std::exchange(paid_route_, {});
                if (joined->plan.action == model::keepalive::Decision::compact) {
                    if (route)
                        publish_hot(transfer::move(route).value(), transfer::move(joined).value());
                    else
                        warn("Paid hot Compact saved route unavailable.", true);
                } else if (!joined->retired && latest_ && latest_turn_ == joined->plan.key.turn &&
                           !stopping_ && joined->outcome) {
                    auto const* receipt = &*joined->outcome;
                    if (receipt->code == model::PaidHeartbeatCode::renewed &&
                        receipt->account.id == joined->plan.key.account &&
                        receipt->account.accepted && receipt->accounted &&
                        receipt->accounting == model::usage::Code::ok &&
                        !receipt->physical_cleanup && !receipt->carrier_cleanup &&
                        receipt->account.renewals > joined->plan.renewals &&
                        receipt->account.expires > joined->plan.expires_at)
                        requested_ = true;
                    else if (receipt->code == model::PaidHeartbeatCode::not_due &&
                             receipt->extent == model::Extent::not_submitted)
                        requested_ = true;
                    else {
                        warn("Paid cache renewal did not confirm a new deadline.");
                        if (receipt->code == model::PaidHeartbeatCode::stopped &&
                            receipt->account.code == model::keepalive::Code::ok &&
                            receipt->account.id == joined->plan.key.account &&
                            !receipt->account.accepted && !receipt->account.in_flight &&
                            receipt->account.release_carrier &&
                            receipt->account.attempts > joined->plan.attempts &&
                            receipt->accounted && receipt->accounting == model::usage::Code::ok &&
                            !receipt->physical_cleanup && !receipt->carrier_cleanup &&
                            joined->plan.expires_at - now() >= 1.) {
                            failed_renewal_.emplace(FailedRenewal{
                                std::exchange(joined->plan.key.anchor, {}), joined->plan.expires_at,
                                receipt->account.stopped == "reasoning_removed"
                                    ? CacheNoticeFallback::reasoning_removed
                                    : CacheNoticeFallback::renewal_not_confirmed});
                            requested_ = true;
                        }
                    }
                }
            }
        }
        while (!timers_.empty()) {
            auto receipt = timers_.front();
            timers_.pop_front();
            timer(receipt);
        }
        while (!physical_.empty()) {
            auto receipt = physical_.front();
            physical_.pop_front();
            physical(receipt);
        }
        joined_query(idle);
        cleanup();
        if (stopping_ || query_ || hot_publication_ || (paid_ && paid_->busy()))
            return;
        if (entry_ && entry_->life->state() == S::Due) {
            if (idle)
                request({revision_, false, entry_->route});
            else
                retry();
        } else if (!entry_ && requested_ && latest_ && idle) {
            requested_ = false;
            request({revision_, true, *latest_});
        }
    }
    void pump(bool idle) {
        return pump(idle, false);
    }

    std::optional<Action> claim(channel::UserRoute route, std::string identity, std::string token) {
        if (!on_owner() || stopping_ || !entry_ || entry_->card.identity != identity ||
            route.scope != entry_->route.scope || route.endpoint != entry_->route.endpoint ||
            route.channel != entry_->route.channel)
            return {};
        std::optional<Action> action;
        if (token == entry_->card.compact)
            action.emplace(Action::compact);
        else if (token == entry_->card.dismiss)
            action.emplace(Action::dismiss);
        else if (token == entry_->card.disable)
            action.emplace(Action::disable);
        if (!action || !std::holds_alternative<Claim>(entry_->life->claim(
                           {route.scope, transfer::move(identity)}, *action, now())))
            return {};
        invalidate(true);
        return action;
    }
};
}
