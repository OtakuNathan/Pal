#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#define SM_DEF "module_publication_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "module_compensation_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::kernel::publication {
using Number = std::uint64_t;
using Phase = jacquard::ModulePublicationPhase;
using CompensationPhase = jacquard::ModuleCompensationPhase;
enum class Command { publish, withdraw, subscribe, unsubscribe };
enum class Code {
    ok,
    invalid,
    busy,
    stale,
    exhausted,
    foreign_owner,
    publication_foreign,
    publication_pending,
    observer_foreign,
    duplicate_observer,
    callback_failed
};
enum class PlanKind { terminal, retry, apply, cleanup };
enum class EffectKind { publish, withdraw };
struct Request {
    Command command;
    std::string name;
    Number handle{}, extra{}; // admission for publish, observer for subscribe
};
struct Published {
    std::string name;
    Number handle{}, admission{};
};
struct Observer {
    std::string name;
    Number owner{}, observer{};
};
struct Effect {
    EffectKind kind;
    Number observer{}, handle{};
};
struct Step {
    Number id{};
    Number observer_owner{};
    std::vector<Effect> effects{};
};
struct Plan {
    Code code = Code::ok;
    PlanKind kind = PlanKind::terminal;
    Number ticket{};
    std::vector<Step> steps{};
};
struct StepReceipt {
    Number id{}, completed{};
    bool failed{};
};
struct Settlement {
    Number ticket{};
    std::vector<StepReceipt> rows;
};
struct View {
    Code code = Code::ok;
    std::vector<Published> handles{};
    std::vector<Observer> observers{};
    std::vector<std::string> pending_publications{}, pending_subscriptions{};
    std::vector<Number> retained{};
};
template <class Machine>
inline auto transition(typename Machine::State source, typename Machine::Event event) noexcept
    -> std::optional<typename Machine::State> {
    auto edges = Machine::edges();
    for (std::size_t i = 0; i < Machine::kNumEdges; ++i)
        if (edges[i].from == source && edges[i].event == event)
            return edges[i].to;
    return {};
}

template <bool resident_affine> class Owner final {
    using P = Phase::State;
    using E = Phase::Event;
    using C = CompensationPhase::State;
    using CE = CompensationPhase::Event;
    struct Compensation {
        Number id{}, observer_owner{}, observer{}, handle{}, previous{};
        C phase = C::Withdraw;
    };
    struct Pending {
        std::string name;
        Number handle{}, observer{};
        std::vector<Compensation> steps;
    };
    enum class PendingKind { publication, subscription };
    struct PendingKey {
        PendingKind kind;
        std::string name;
    };
    struct Active {
        Request request;
        Plan plan;
        std::optional<PendingKey> pending{};
    };
    const std::thread::id owner_ = std::this_thread::get_id();
    P phase_ = P::Idle;
    Number next_ticket_ = 1, next_step_ = 1;
    std::vector<Published> handles_;
    std::vector<Observer> observers_;
    std::vector<Pending> pending_publications_, pending_subscriptions_;
    std::optional<Active> active_;

    bool on_owner() const noexcept {
        if constexpr (resident_affine)
            return owner_ == std::this_thread::get_id();
        return true;
    }
    bool move(E event) noexcept {
        auto next = transition<Phase>(phase_, event);
        if (!next)
            return false;
        phase_ = *next;
        return true;
    }
    Number allocate(Number& next) noexcept {
        return next == std::numeric_limits<Number>::max() ? 0 : next++;
    }
    auto current_handle(std::string const& name) {
        return std::ranges::find(handles_, name, &Published::name);
    }
    auto current_observer(std::string const& name) {
        return std::ranges::find(observers_, name, &Observer::name);
    }
    auto& pending(PendingKind kind) noexcept {
        return kind == PendingKind::publication ? pending_publications_ : pending_subscriptions_;
    }
    auto pending_at(PendingKind kind, std::string const& name) {
        return std::ranges::find(pending(kind), name, &Pending::name);
    }
    static bool discard_restoration(Compensation& value) noexcept {
        if (!value.previous)
            return true;
        auto next = transition<CompensationPhase>(value.phase, CE::DiscardRestoration);
        if (!next)
            return false;
        if (value.phase == C::Restore)
            value.handle = value.previous;
        value.previous = 0;
        value.phase = *next;
        return true;
    }
    static Step compensation_effect(Compensation const& value) {
        Step step{value.id, value.observer_owner};
        if (value.phase == C::Withdraw)
            step.effects.push_back({EffectKind::withdraw, value.observer, value.handle});
        if (value.previous)
            step.effects.push_back({EffectKind::publish, value.observer, value.previous});
        return step;
    }
    Plan finish(E event, Code code = Code::ok) {
        if (!move(event))
            return {Code::invalid};
        active_.reset();
        return {code};
    }
    Plan offer(PlanKind kind, std::vector<Step> steps, E event,
               std::optional<PendingKey> key = {}) {
        auto ticket = allocate(next_ticket_);
        if (!ticket) {
            if (phase_ == P::Checking)
                return finish(E::Finish, Code::exhausted);
            // The attempted publication already owns its pending compensation.
            // No new callback was offered, so retain that debt and finish the
            // original transaction instead of inventing an awaiting receipt.
            if (phase_ == P::ApplyAwait && event == E::ApplyNeedsCleanup)
                return finish(E::ApplyFailed, Code::exhausted);
            return {Code::exhausted};
        }
        if (!move(event))
            return {Code::invalid};
        active_->pending = std::move(key);
        active_->plan = {Code::ok, kind, ticket, std::move(steps)};
        return active_->plan;
    }
    Plan retry(PendingKind kind, std::string const& name, Number observer_owner = 0) {
        auto& rows = pending(kind);
        auto item = pending_at(kind, name);
        if (item == rows.end())
            return {Code::invalid};
        std::vector<Step> steps;
        for (auto const& compensation : item->steps)
            if (!observer_owner || compensation.observer_owner == observer_owner)
                steps.push_back(compensation_effect(compensation));
        if (steps.empty())
            return {Code::invalid};
        return offer(PlanKind::retry, std::move(steps), E::OfferRetry, PendingKey{kind, name});
    }
    bool commit(Request request) {
        auto published = current_handle(request.name);
        auto observer = current_observer(request.name);
        switch (request.command) {
        case Command::publish:
            if (published == handles_.end())
                handles_.push_back({std::move(request.name), request.handle, request.extra});
            else {
                published->handle = request.handle;
                published->admission = request.extra;
            }
            return true;
        case Command::withdraw:
            if (published == handles_.end() || published->handle != request.handle)
                return false;
            handles_.erase(published);
            return true;
        case Command::subscribe:
            if (observer != observers_.end())
                return false;
            observers_.push_back({std::move(request.name), request.handle, request.extra});
            return true;
        case Command::unsubscribe:
            if (observer == observers_.end() || observer->owner != request.handle)
                return false;
            observers_.erase(observer);
            return true;
        }
        return false;
    }
    Plan checking() {
        auto request = active_->request;
        auto published = current_handle(request.name);
        auto observer = current_observer(request.name);
        if (request.command == Command::publish || request.command == Command::withdraw) {
            auto item = pending_at(PendingKind::publication, request.name);
            if (item != pending_publications_.end()) {
                if (item->handle != request.handle) {
                    auto code = request.command == Command::publish ? Code::publication_foreign
                                : published != handles_.end() && published->handle == request.handle
                                    ? Code::publication_pending
                                    : Code::ok;
                    return finish(E::Finish, code);
                }
                if (request.command == Command::withdraw && published != handles_.end() &&
                    published->handle == request.handle)
                    for (auto& step : item->steps)
                        if (!discard_restoration(step))
                            return finish(E::Finish, Code::invalid);
                return retry(PendingKind::publication, request.name);
            }
        } else {
            auto item = pending_at(PendingKind::subscription, request.name);
            if (item != pending_subscriptions_.end()) {
                if (request.command == Command::subscribe &&
                    (item->handle != request.handle || item->observer != request.extra))
                    return finish(E::Finish, Code::observer_foreign);
                if (item->handle == request.handle)
                    return retry(PendingKind::subscription, request.name);
            }
        }
        std::vector<Step> steps;
        auto append = [&](Number observer_owner, Number callback, Number subject,
                          EffectKind effect) {
            auto id = allocate(next_step_);
            if (!id)
                return false;
            steps.push_back({id, observer_owner, {{effect, callback, subject}}});
            return true;
        };
        switch (request.command) {
        case Command::publish:
            if (published != handles_.end() && published->handle == request.handle &&
                published->admission == request.extra)
                return finish(E::Finish);
            for (auto const& row : observers_)
                if (!append(row.owner, row.observer, request.handle, EffectKind::publish))
                    return finish(E::Finish, Code::exhausted);
            break;
        case Command::withdraw:
            if (published == handles_.end() || published->handle != request.handle)
                return finish(E::Finish);
            for (auto const& row : observers_)
                if (!append(row.owner, row.observer, request.handle, EffectKind::withdraw))
                    return finish(E::Finish, Code::exhausted);
            break;
        case Command::subscribe:
            if (observer != observers_.end())
                return finish(E::Finish, observer->owner == request.handle &&
                                                 observer->observer == request.extra
                                             ? Code::ok
                                             : Code::duplicate_observer);
            for (auto const& row : handles_)
                if (!append(request.handle, request.extra, row.handle, EffectKind::publish))
                    return finish(E::Finish, Code::exhausted);
            break;
        case Command::unsubscribe:
            if (observer == observers_.end() || observer->owner != request.handle)
                return finish(E::Finish);
            for (auto& item : pending_publications_) {
                bool found = false;
                for (auto& step : item.steps)
                    if (step.observer_owner == request.handle) {
                        found = true;
                        if (!discard_restoration(step))
                            return finish(E::Finish, Code::invalid);
                    }
                if (found)
                    return retry(PendingKind::publication, item.name, request.handle);
            }
            for (auto const& row : handles_)
                if (!append(request.handle, observer->observer, row.handle, EffectKind::withdraw))
                    return finish(E::Finish, Code::exhausted);
            break;
        }
        if (steps.empty())
            return finish(E::Finish, commit(std::move(request)) ? Code::ok : Code::invalid);
        return offer(PlanKind::apply, std::move(steps), E::OfferApply);
    }
    static bool valid_receipts(Plan const& plan, Settlement const& receipt) noexcept {
        if (receipt.ticket != plan.ticket || receipt.rows.size() > plan.steps.size())
            return false;
        bool apply = plan.kind == PlanKind::apply;
        if (!apply && receipt.rows.size() != plan.steps.size())
            return false;
        bool failed = false;
        for (std::size_t i = 0; i < receipt.rows.size(); ++i) {
            auto const& step = plan.steps[i];
            auto const& row = receipt.rows[i];
            if (row.id != step.id || row.completed > step.effects.size() ||
                row.failed != (row.completed != step.effects.size()))
                return false;
            if (apply && failed)
                return false;
            failed |= row.failed;
        }
        return !apply || failed || receipt.rows.size() == plan.steps.size();
    }
    bool settle_compensation(Settlement const& receipt) {
        if (!active_->pending)
            return false;
        auto key = *active_->pending;
        auto& rows = pending(key.kind);
        auto item = pending_at(key.kind, key.name);
        if (item == rows.end())
            return false;
        // Prevalidate every exact step/transition before committing any phase.
        std::vector<std::pair<Number, C>> phases;
        phases.reserve(receipt.rows.size());
        for (auto const& row : receipt.rows) {
            auto at = std::ranges::find(item->steps, row.id, &Compensation::id);
            if (at == item->steps.end())
                return false;
            auto phase = at->phase;
            for (Number done = 0; done < row.completed; ++done) {
                auto event = phase == C::Withdraw
                                 ? (at->previous ? CE::WithdrawContinue : CE::WithdrawDone)
                                 : CE::RestoreDone;
                auto next = transition<CompensationPhase>(phase, event);
                if (!next)
                    return false;
                phase = *next;
            }
            phases.emplace_back(row.id, phase);
        }
        for (auto [id, phase] : phases)
            std::ranges::find(item->steps, id, &Compensation::id)->phase = phase;
        std::erase_if(item->steps, [](auto const& step) { return step.phase == C::Done; });
        if (item->steps.empty())
            rows.erase(item);
        return true;
    }
    Plan failed_apply(Settlement const& receipt) {
        auto request = active_->request;
        if (request.command == Command::withdraw || request.command == Command::unsubscribe)
            return finish(E::ApplyFailed, Code::callback_failed);
        auto kind = request.command == Command::publish ? PendingKind::publication
                                                        : PendingKind::subscription;
        auto previous = current_handle(request.name);
        Number prior =
            kind == PendingKind::publication && previous != handles_.end() ? previous->handle : 0;
        Pending item{request.name,
                     request.handle,
                     request.command == Command::subscribe ? request.extra : 0,
                     {}};
        for (std::size_t i = receipt.rows.size(); i > 0; --i) {
            auto const& step = active_->plan.steps[i - 1];
            auto const& effect = step.effects.front();
            item.steps.push_back(
                {step.id, step.observer_owner, effect.observer, effect.handle, prior});
        }
        std::vector<Step> steps;
        for (auto const& step : item.steps)
            steps.push_back(compensation_effect(step));
        pending(kind).push_back(std::move(item));
        return offer(PlanKind::cleanup, std::move(steps), E::ApplyNeedsCleanup,
                     PendingKey{kind, request.name});
    }

  public:
    Owner() = default;
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    [[nodiscard]] Plan begin(Request request) {
        if (!on_owner())
            return {Code::foreign_owner};
        if (phase_ != P::Idle || active_)
            return {Code::busy};
        if (static_cast<unsigned>(request.command) > static_cast<unsigned>(Command::unsubscribe) ||
            !request.handle || request.name.empty() ||
            request.name.find('\0') != request.name.npos ||
            ((request.command == Command::publish || request.command == Command::subscribe) !=
             (request.extra != 0)))
            return {Code::invalid};
        if (!move(E::Start))
            return {Code::invalid};
        active_.emplace(Active{std::move(request), {}});
        return checking();
    }
    [[nodiscard]] Plan settle(Settlement receipt) {
        if (!on_owner())
            return {Code::foreign_owner};
        if (!active_ || phase_ == P::Idle || !valid_receipts(active_->plan, receipt))
            return {Code::stale};
        auto failed = std::ranges::any_of(receipt.rows, &StepReceipt::failed);
        if (phase_ == P::ApplyAwait) {
            if (failed)
                return failed_apply(receipt);
            return finish(E::ApplyOK, commit(active_->request) ? Code::ok : Code::invalid);
        }
        if (phase_ != P::RetryAwait && phase_ != P::CleanupAwait)
            return {Code::invalid};
        if (!settle_compensation(receipt))
            return {Code::invalid};
        if (phase_ == P::CleanupAwait)
            return finish(E::CleanupSettled, Code::callback_failed);
        if (failed)
            return finish(E::RetryFailed, Code::callback_failed);
        if (!move(E::RetryOK))
            return {Code::invalid};
        return checking();
    }
    [[nodiscard]] View read() const {
        if (!on_owner())
            return {Code::foreign_owner};
        View result{Code::ok, handles_, observers_};
        std::set<Number> retained;
        auto keep = [&](Number token) {
            if (token)
                retained.insert(token);
        };
        for (auto const& row : handles_) {
            keep(row.handle);
            keep(row.admission);
        }
        for (auto const& row : observers_) {
            keep(row.owner);
            keep(row.observer);
        }
        auto keep_pending = [&](auto const& pending, auto& names) {
            for (auto const& item : pending) {
                names.push_back(item.name);
                keep(item.handle);
                keep(item.observer);
                for (auto const& step : item.steps) {
                    keep(step.observer_owner);
                    keep(step.observer);
                    keep(step.handle);
                    keep(step.previous);
                }
            }
        };
        keep_pending(pending_publications_, result.pending_publications);
        keep_pending(pending_subscriptions_, result.pending_subscriptions);
        if (active_) {
            keep(active_->request.handle);
            keep(active_->request.extra);
            for (auto const& step : active_->plan.steps) {
                keep(step.observer_owner);
                for (auto const& effect : step.effects) {
                    keep(effect.observer);
                    keep(effect.handle);
                }
            }
        }
        result.retained.assign(retained.begin(), retained.end());
        return result;
    }
};
using ResidentOwner = Owner<true>;
using SerializedOwner = Owner<false>;
}
