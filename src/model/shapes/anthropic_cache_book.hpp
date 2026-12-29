#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "wire_json.hpp"
#include "pal_native/anthropic_cache_evidence.hpp"
#include "shape_validation.hpp"
#include <cmath>
#include <compare>
#include <map>
#include <optional>
#include <span>
#include <array>
#define SM_DEF "anthropic_cache_phase.inc"
#include <jacquard/machine.hpp>
#undef SM_DEF

namespace pal::native_v1::model::shapes::anthropic_cache {

struct Phase final : jacquard::AnthropicCachePhase::Machine<Phase> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Phase::validate_rulebook());

using namespace pal::native_v1::model::anthropic_cache;
using Lookup = ShapeResult<Fact>;
// Shape-owned retained span indices implement this lookup contract. A miss
// by ID can take the cold fingerprint-rename path; normal preparation asks
// only for the two old boundaries and the three current regional targets.
template <class Index>
concept SpanIndex = requires(Index spans, std::string_view key, ir::Region region, bool complete) {
    { spans.by_id(key) } -> std::same_as<Lookup>;
    { spans.first_fingerprint(key) } -> std::same_as<Lookup>;
    { spans.latest(region, complete) } -> std::same_as<Lookup>;
};

struct TrackState {
    Fact submitted;
    std::uint64_t submitted_sequence = 0, last_recorded_sequence = 0, accumulated = 0,
                  submitted_at = 0;
    Decision last_decision = Decision::unavailable;
    void clear() noexcept {
        submitted.reset();
        submitted_sequence = 0;
        last_recorded_sequence = 0;
        accumulated = 0;
        submitted_at = 0;
        last_decision = Decision::unavailable;
    }
};
struct Data {
    TrackState anchor, frontier;
    std::string anchor_base;
    std::optional<Epoch> frontier_epoch;
};
struct Snapshot {
    std::uint64_t incarnation, sequence, last_success;
    Phase::State phase;
    Data data;
};

enum class Settlement : std::uint8_t { accepted, stale, wrong_phase, invalid_receipt };
inline bool valid_fact(SpanFact const* fact) noexcept {
    if (fact->message_id.empty() ||
        (fact->fingerprint.size() != 64 && !fact->fingerprint.empty()) ||
        fact->fingerprint.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    if (fact->fingerprint.empty() != (fact->tokens == 0))
        return false;
    if (fact->target && ((fact->target->root == Root::system && fact->target->block) ||
                         (fact->target->root == Root::messages && !fact->target->block)))
        return false;
    return true;
}
inline bool valid_lookup(Fact const* value) noexcept {
    return !*value || valid_fact(&**value);
}
inline std::uint64_t tokens(Fact const* value) noexcept {
    return *value ? (*value)->tokens : 0;
}
inline bool same_boundary(Fact const* a, Fact const* b) noexcept {
    return (!*a && !*b) || (*a && *b && (*a)->message_id == (*b)->message_id &&
                            (*a)->fingerprint == (*b)->fingerprint);
}
inline ShapeResult<bool> invalidate(TrackState* track, SpanIndex auto* index) {
    if (!track->submitted)
        return false;
    auto found = index->by_id(track->submitted->message_id);
    if (std::holds_alternative<Failure>(found))
        return std::get<Failure>(transfer::move(found));
    auto current = std::get<0>(transfer::move(found));
    if (!valid_lookup(&current))
        return invalid_shape_request("invalid Anthropic span evidence");
    if (current && current->message_id != track->submitted->message_id)
        return invalid_shape_request("Anthropic span ID lookup mismatch");
    if (!current) {
        auto renamed = index->first_fingerprint(track->submitted->fingerprint);
        if (std::holds_alternative<Failure>(renamed))
            return std::get<Failure>(transfer::move(renamed));
        if (auto match = std::get<0>(transfer::move(renamed)))
            current.emplace(*transfer::move(match));
        if (!valid_lookup(&current))
            return invalid_shape_request("invalid Anthropic span evidence");
        if (current && current->fingerprint != track->submitted->fingerprint)
            return invalid_shape_request("Anthropic fingerprint lookup mismatch");
    }
    if (!current || current->fingerprint.empty() ||
        current->fingerprint != track->submitted->fingerprint) {
        track->clear();
        return true;
    }
    track->submitted.emplace(*transfer::move(current));
    return false;
}
inline ShapeResult<TrackPlan> evaluate(Track name, Ttl ttl, std::optional<Epoch> epoch,
                                       TrackState const* state, Fact target, std::uint64_t fallback,
                                       Economics policy) {
    TrackPlan plan{name,
                   ttl,
                   Decision::unavailable,
                   transfer::move(epoch),
                   state->submitted,
                   transfer::move(target)};
    if (!plan.target)
        return plan;
    auto target_tokens = plan.target->tokens;
    if (same_boundary(&plan.submitted, &plan.target)) {
        plan.decision = Decision::submitted_reuse;
        plan.base = target_tokens;
        return plan;
    }
    plan.base = std::min(target_tokens, std::max(tokens(&plan.submitted), fallback));
    plan.delta = target_tokens - plan.base;
    if (plan.delta > std::numeric_limits<std::uint64_t>::max() - state->accumulated)
        return invalid_shape_request("Anthropic economic token extent");
    plan.projected = state->accumulated + plan.delta;
    // Keep the old operation order and double rounding, not an FMA.
    volatile double read_value =
        static_cast<double>(plan.projected) * std::max(0., 1. - policy.read);
    auto write = name == Track::anchor ? policy.anchor_write : policy.frontier_write;
    volatile double write_value = static_cast<double>(plan.delta) * std::max(0., write - 1.);
    plan.net = read_value - write_value;
    if (!std::isfinite(plan.net))
        return invalid_shape_request("Anthropic economic estimate extent");
    if (target_tokens < policy.minimum)
        plan.decision = Decision::below_provider_minimum;
    else if (plan.net >= static_cast<double>(policy.threshold)) {
        plan.decision = Decision::economic_advance;
        plan.candidate = true;
    } else
        plan.decision = Decision::economic_batching;
    return plan;
}
inline bool append_unique(Points* points, Label label, Ttl ttl, SpanFact const* span) {
    for (auto it = points->begin(); it != points->end(); ++it)
        if (it->span.message_id == span->message_id)
            return true;
    return points->push({label, ttl, *span});
}
inline bool schedule(TrackPlan* track, Points* points) {
    if (!track->candidate)
        return true;
    if (!track->target) {
        track->candidate = false;
        track->decision = Decision::target_unavailable;
        return true;
    }
    if (points->size() >= 4) {
        track->candidate = false;
        track->decision = Decision::slot_deferred;
        return true;
    }
    return append_unique(
        points, track->track == Track::anchor ? Label::anchor_candidate : Label::frontier_candidate,
        track->ttl, &*track->target);
}
// Stage ledger mutations with the proposed request. Publish both only after
// all lookups, estimates and marker slots have been validated.
struct Candidate {
    Data data;
    ShapeResult<Plan> prepare(Ticket ticket, std::string frontier_turn, Economics policy,
                              SpanIndex auto* index) {
        if (!policy.valid())
            return invalid_shape_request("invalid Anthropic economic policy");
        auto read = [index](ir::Region region, bool complete) -> Lookup {
            auto result = index->latest(region, complete);
            if (std::holds_alternative<Failure>(result))
                return std::get<Failure>(transfer::move(result));
            auto const* value = &std::get<0>(result);
            if (!valid_lookup(value))
                return invalid_shape_request("invalid Anthropic span evidence");
            if (*value && (!(*value)->cacheable() || (*value)->region != region ||
                           (complete && !(*value)->complete)))
                return invalid_shape_request("Anthropic regional span lookup mismatch");
            return result;
        };
        auto stable_result = read(ir::Region::stable_system, false);
        if (std::holds_alternative<Failure>(stable_result))
            return std::get<Failure>(transfer::move(stable_result));
        auto stable = std::get<0>(transfer::move(stable_result));
        auto anchor_result = read(ir::Region::active_input, false);
        if (std::holds_alternative<Failure>(anchor_result))
            return std::get<Failure>(transfer::move(anchor_result));
        auto anchor = std::get<0>(transfer::move(anchor_result));
        auto frontier_result = read(ir::Region::active_history, true);
        if (std::holds_alternative<Failure>(frontier_result))
            return std::get<Failure>(transfer::move(frontier_result));
        auto frontier = std::get<0>(transfer::move(frontier_result));
        auto invalidated = invalidate(&data.anchor, index);
        if (std::holds_alternative<Failure>(invalidated))
            return std::get<Failure>(transfer::move(invalidated));
        if (std::get<0>(invalidated)) {
            data.frontier.clear();
            data.frontier_epoch.reset();
        }
        auto frontier_invalid = invalidate(&data.frontier, index);
        if (std::holds_alternative<Failure>(frontier_invalid))
            return std::get<Failure>(transfer::move(frontier_invalid));
        auto stable_fingerprint = stable ? stable->fingerprint : std::string{};
        if (!data.anchor.submitted) {
            if (!data.anchor_base.empty() && data.anchor_base != stable_fingerprint) {
                data.anchor.clear();
                data.frontier.clear();
                data.frontier_epoch.reset();
            }
            data.anchor_base.assign(transfer::move(stable_fingerprint));
        }
        auto epoch = anchor
                         ? std::optional(Epoch{transfer::move(frontier_turn), anchor->fingerprint})
                         : std::nullopt;
        if (data.frontier_epoch != epoch) {
            data.frontier.clear();
            if (epoch)
                data.frontier_epoch.emplace(*epoch);
            else
                data.frontier_epoch.reset();
        }
        auto stable_base = stable && stable->tokens >= policy.minimum ? stable->tokens : 0;
        auto estimate = std::max(tokens(&anchor), tokens(&frontier));
        auto a = evaluate(Track::anchor, Ttl::hour, {}, &data.anchor, transfer::move(anchor),
                          stable_base, policy);
        if (std::holds_alternative<Failure>(a))
            return std::get<Failure>(transfer::move(a));

        auto f = evaluate(Track::frontier, Ttl::five_minutes, epoch, &data.frontier,
                          transfer::move(frontier),
                          std::max(stable_base, tokens(&data.anchor.submitted)), policy);
        if (std::holds_alternative<Failure>(f))
            return std::get<Failure>(transfer::move(f));
        Plan plan{transfer::move(ticket),
                  std::get<0>(transfer::move(a)),
                  std::get<0>(transfer::move(f)),
                  {},
                  estimate};
        // Portable last_decision is captured before slot scheduling.
        data.anchor.last_decision = plan.anchor.decision;
        data.frontier.last_decision = plan.frontier.decision;
        if (stable && stable->tokens >= policy.minimum)
            if (!append_unique(&plan.points, Label::stable, Ttl::hour, &*stable))
                return invalid_shape_request("Anthropic marker slot extent");
        if (plan.anchor.submitted)
            if (!append_unique(&plan.points, Label::anchor_submitted, Ttl::hour,
                               &*plan.anchor.submitted))
                return invalid_shape_request("Anthropic marker slot extent");
        if (plan.frontier.submitted)
            if (!append_unique(&plan.points, Label::frontier_submitted, Ttl::five_minutes,
                               &*plan.frontier.submitted))
                return invalid_shape_request("Anthropic marker slot extent");
        if (!schedule(&plan.anchor, &plan.points))
            return invalid_shape_request("Anthropic marker slot extent");
        if (!schedule(&plan.frontier, &plan.points))
            return invalid_shape_request("Anthropic marker slot extent");
        std::ranges::sort(plan.points, {}, &Breakpoint::position);
        return plan;
    }
};
inline bool record_track(TrackState* state, TrackPlan const* plan, std::uint64_t sequence,
                         std::span<std::string const> applied, std::uint64_t now) {
    if (sequence <= state->last_recorded_sequence)
        return true;
    state->last_recorded_sequence = sequence;
    if (plan->candidate && plan->target &&
        std::find(applied.begin(), applied.end(), plan->target->message_id) != applied.end()) {
        if (!state->submitted || state->submitted->message_id != plan->target->message_id)
            state->submitted_at = now;
        state->submitted.emplace(*plan->target);
        state->submitted_sequence = sequence;
        state->accumulated = 0;
        return true;
    }
    if (!plan->delta || !same_boundary(&plan->submitted, &state->submitted))
        return true;
    if (plan->delta > std::numeric_limits<std::uint64_t>::max() - state->accumulated)
        return false;
    state->accumulated += plan->delta;
    return true;
}

// A single owner-loop book. No codec or Python facade owns an independent
// mutable copy of a track. Receipts bind both scope incarnation and plan
// sequence so replacing a pending request or evicting a scope cannot cause
// an old result to settle a newly created scope.
class Book {
    struct Scope {
        Phase phase;
        // Empty only during insertion of a fresh scope. Publish the fully
        // validated track pair as a single generation, including its epoch.
        std::optional<Data> committed;
        std::optional<Plan> pending;
        std::uint64_t incarnation = 0, sequence = 0, last_success = 0, touched = 0;
    };
    std::map<ScopeKey, Scope> scopes_;
    using Age = std::pair<std::uint64_t, std::uint64_t>;
    std::map<Age, ScopeKey> age_;
    std::uint64_t next_incarnation_ = 1;
    std::size_t maximum_;
    std::uint64_t ttl_;
    template <Phase::Event Event> static void transition(Scope* scope) noexcept {
        if (!scope->phase.template dispatch<Event>())
            std::terminate(); // validated owner action, not input refusal
    }
    void touch(ScopeKey const* key, Scope* scope, std::uint64_t now) {
        age_.erase({scope->touched, scope->incarnation});
        scope->touched = now;
        age_.emplace(Age{now, scope->incarnation}, *key);
    }
    void erase(typename std::map<ScopeKey, Scope>::iterator it) {
        transition<Phase::Event::Retire>(&it->second);
        age_.erase({it->second.touched, it->second.incarnation});
        scopes_.erase(it);
    }
    void prune(ScopeKey const* keep, std::uint64_t now) {
        for (auto it = age_.begin(); it != age_.end();) {
            bool expired = now >= it->first.first && now - it->first.first > ttl_;
            if (!expired && scopes_.size() <= maximum_)
                break;
            auto victim = scopes_.find(it->second);
            ++it;
            if (victim == scopes_.end())
                std::terminate();
            if (victim->first != *keep)
                erase(victim);
        }
    }
    static bool has_target(Points const* points, std::string_view id) noexcept {
        for (auto it = points->begin(); it != points->end(); ++it)
            if (it->span.message_id == id && it->span.target)
                return true;
        return false;
    }
    Scope* find(Ticket const* ticket) noexcept {
        auto found = scopes_.find(ticket->scope);
        if (found == scopes_.end() || found->second.incarnation != ticket->incarnation ||
            found->second.sequence != ticket->sequence || !found->second.pending)
            return nullptr;
        return &found->second;
    }

  public:
    Book() : Book(256) {}
    explicit Book(std::size_t maximum) : Book(maximum, 30 * 60 * 1000) {}
    explicit Book(std::size_t maximum, std::uint64_t ttl_ms)
        : maximum_(std::max<std::size_t>(1, maximum)), ttl_(ttl_ms) {}
    Book(Book const&) = delete;
    Book& operator=(Book const&) = delete;
    ShapeResult<Plan> prepare(ScopeKey key, std::string frontier_turn, Economics policy,
                              SpanIndex auto* index, std::uint64_t now) {
        auto it = scopes_.find(key);
        bool fresh = it == scopes_.end();
        if (fresh && !next_incarnation_)
            return failure(FailureKind::unavailable, Extent::not_submitted,
                           "Anthropic cache scope identity exhausted");
        if (!fresh && (now < it->second.touched ||
                       it->second.sequence == std::numeric_limits<std::uint64_t>::max()))
            return invalid_shape_request("Anthropic scope clock or sequence extent");
        auto sequence = fresh ? 1 : it->second.sequence + 1;
        auto incarnation = fresh ? next_incarnation_ : it->second.incarnation;
        Candidate candidate{fresh ? Data{} : *it->second.committed};
        auto value = candidate.prepare(Ticket{key, incarnation, sequence},
                                       transfer::move(frontier_turn), policy, index);
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        auto plan = std::get<0>(transfer::move(value));
        auto* scope = fresh ? &scopes_.try_emplace(key).first->second : &it->second;
        if (fresh)
            scope->incarnation = next_incarnation_++;
        transition<Phase::Event::Prepare>(scope);
        scope->sequence = sequence;
        scope->committed.emplace(transfer::move(candidate).data);
        scope->pending.emplace(plan);
        touch(&key, scope, now);
        prune(&key, now);
        return plan;
    }
    Settlement admit(Ticket const* ticket) noexcept {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        if (scope->phase.state() != Phase::State::Prepared)
            return Settlement::wrong_phase;
        transition<Phase::Event::Admit>(scope);
        return Settlement::accepted;
    }
    Settlement join(Ticket const* ticket) noexcept {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        if (scope->phase.state() != Phase::State::Submitted)
            return Settlement::wrong_phase;
        transition<Phase::Event::Join>(scope);
        return Settlement::accepted;
    }
    ShapeResult<Settlement> succeed(Ticket const* ticket, std::span<std::string const> applied,
                                    std::uint64_t now) {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        if (scope->phase.state() != Phase::State::Joined)
            return Settlement::wrong_phase;
        if (now < scope->touched || applied.size() > 4)
            return Settlement::invalid_receipt;
        auto const* plan = &*scope->pending;
        for (std::size_t i = 0; i < applied.size(); ++i) {
            if (std::find(applied.begin(), applied.begin() + static_cast<std::ptrdiff_t>(i),
                          applied[i]) != applied.begin() + static_cast<std::ptrdiff_t>(i) ||
                !has_target(&plan->points, applied[i]))
                return Settlement::invalid_receipt;
        }
        auto candidate = *scope->committed;
        if (!record_track(&candidate.anchor, &plan->anchor, ticket->sequence, applied, now))
            return invalid_shape_request("Anthropic accumulated token extent");
        if (plan->frontier.epoch == candidate.frontier_epoch)
            if (!record_track(&candidate.frontier, &plan->frontier, ticket->sequence, applied, now))
                return invalid_shape_request("Anthropic accumulated token extent");
        transition<Phase::Event::Succeed>(scope);
        scope->committed.emplace(transfer::move(candidate));
        scope->last_success = ticket->sequence;
        scope->pending.reset();
        touch(&ticket->scope, scope, now);
        prune(&ticket->scope, now);
        return Settlement::accepted;
    }
    Settlement fail(Ticket const* ticket) noexcept {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        auto phase = scope->phase.state();
        if (phase != Phase::State::Prepared && phase != Phase::State::Submitted &&
            phase != Phase::State::Joined)
            return Settlement::wrong_phase;
        transition<Phase::Event::Fail>(scope);
        scope->pending.reset();
        return Settlement::accepted;
    }
    bool retire(ScopeKey const* key) {
        auto found = scopes_.find(*key);
        if (found == scopes_.end())
            return false;
        erase(found);
        return true;
    }
    std::uint64_t retire_turn(std::string_view turn) {
        if (turn.empty())
            return 0; // unscoped calls have no turn-close authority
        std::uint64_t count = 0;
        for (auto it = scopes_.begin(); it != scopes_.end();) {
            auto current = it++;
            if (current->first.turn == turn) {
                erase(current);
                ++count;
            }
        }
        return count;
    }
    [[nodiscard]] std::optional<LedgerObservation> observe(Ticket const* ticket,
                                                           std::uint64_t now) const noexcept {
        auto found = scopes_.find(ticket->scope);
        if (found == scopes_.end() || found->second.incarnation != ticket->incarnation ||
            found->second.sequence != ticket->sequence || now < found->second.touched)
            return {};
        auto const* value = &found->second;
        auto track = [](TrackState const* state) {
            return TrackObservation{bool(state->submitted),    tokens(&state->submitted),
                                    state->accumulated,        state->submitted_at,
                                    state->submitted_sequence, state->last_recorded_sequence};
        };
        return LedgerObservation{now, value->last_success, track(&value->committed->anchor),
                                 track(&value->committed->frontier)};
    }
    [[nodiscard]] std::optional<Snapshot> snapshot(ScopeKey const* key) const {
        auto it = scopes_.find(*key);
        if (it == scopes_.end())
            return {};
        auto const* scope = &it->second;
        return Snapshot{scope->incarnation, scope->sequence, scope->last_success,
                        scope->phase.state(), *scope->committed};
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return scopes_.size();
    }
};
}
