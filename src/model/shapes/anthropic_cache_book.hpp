#pragma once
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
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());

using namespace pal::native_v1::model::anthropic_cache;
using Lookup = ShapeResult<Fact>;
// Shape-owned retained span indices implement this lookup contract. A miss
// by ID can take the cold fingerprint-rename path; normal preparation asks
// only for the two old boundaries and the three current regional targets.
template <class Index>
concept SpanIndex = requires(Index& spans, std::string_view key, ir::Region region, bool complete) {
    { spans.by_id(key) } -> std::same_as<Lookup>;
    { spans.first_fingerprint(key) } -> std::same_as<Lookup>;
    { spans.latest(region, complete) } -> std::same_as<Lookup>;
};

struct TrackState {
    Fact submitted;
    std::uint64_t submitted_sequence = 0, last_recorded_sequence = 0, accumulated = 0,
                  submitted_at = 0;
    Decision last_decision = Decision::unavailable;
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
inline bool valid_fact(SpanFact const& fact) noexcept {
    if (fact.message_id.empty() || (fact.fingerprint.size() != 64 && !fact.fingerprint.empty()) ||
        fact.fingerprint.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    if (fact.fingerprint.empty() != (fact.tokens == 0))
        return false;
    if (fact.target && ((fact.target->root == Root::system && fact.target->block) ||
                        (fact.target->root == Root::messages && !fact.target->block)))
        return false;
    return true;
}
inline ShapeStatus validate_lookup(Fact const& value) {
    if (value && !valid_fact(*value))
        return invalid_shape_request("invalid Anthropic span evidence");
    return {};
}
inline std::uint64_t tokens(Fact const& value) noexcept {
    return value ? value->tokens : 0;
}
inline bool same_boundary(Fact const& a, Fact const& b) noexcept {
    return (!a && !b) ||
           (a && b && a->message_id == b->message_id && a->fingerprint == b->fingerprint);
}
inline ShapeResult<bool> invalidate(TrackState& track, SpanIndex auto& index) {
    if (!track.submitted)
        return false;
    auto found = index.by_id(track.submitted->message_id);
    if (auto* error = std::get_if<Failure>(&found))
        return std::move(*error);
    auto current = std::move(std::get<0>(found));
    if (auto error = validate_lookup(current))
        return std::move(*error);
    if (current && current->message_id != track.submitted->message_id)
        return invalid_shape_request("Anthropic span ID lookup mismatch");
    if (!current) {
        auto renamed = index.first_fingerprint(track.submitted->fingerprint);
        if (auto* error = std::get_if<Failure>(&renamed))
            return std::move(*error);
        current = std::move(std::get<0>(renamed));
        if (auto error = validate_lookup(current))
            return std::move(*error);
        if (current && current->fingerprint != track.submitted->fingerprint)
            return invalid_shape_request("Anthropic fingerprint lookup mismatch");
    }
    if (!current || current->fingerprint.empty() ||
        current->fingerprint != track.submitted->fingerprint) {
        track = {};
        return true;
    }
    track.submitted = std::move(current);
    return false;
}
inline ShapeResult<TrackPlan> evaluate(Track name, Ttl ttl, std::optional<Epoch> epoch,
                                       TrackState const& state, Fact target, std::uint64_t fallback,
                                       Economics policy) {
    TrackPlan plan{
        name, ttl, Decision::unavailable, std::move(epoch), state.submitted, std::move(target)};
    if (!plan.target)
        return plan;
    auto target_tokens = plan.target->tokens;
    if (same_boundary(plan.submitted, plan.target)) {
        plan.decision = Decision::submitted_reuse;
        plan.base = target_tokens;
        return plan;
    }
    plan.base = std::min(target_tokens, std::max(tokens(plan.submitted), fallback));
    plan.delta = target_tokens - plan.base;
    if (plan.delta > std::numeric_limits<std::uint64_t>::max() - state.accumulated)
        return invalid_shape_request("Anthropic economic token extent");
    plan.projected = state.accumulated + plan.delta;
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
inline ShapeStatus append_unique(Points& points, Label label, Ttl ttl, SpanFact const& span) {
    if (std::any_of(points.begin(), points.end(),
                    [&](auto const& point) { return point.span.message_id == span.message_id; }))
        return {};
    if (!points.push({label, ttl, span}))
        return invalid_shape_request("Anthropic marker slot extent");
    return {};
}
inline ShapeStatus schedule(TrackPlan& track, Points& points) {
    if (!track.candidate)
        return {};
    if (!track.target) {
        track.candidate = false;
        track.decision = Decision::target_unavailable;
        return {};
    }
    if (points.size() >= 4) {
        track.candidate = false;
        track.decision = Decision::slot_deferred;
        return {};
    }
    return append_unique(
        points, track.track == Track::anchor ? Label::anchor_candidate : Label::frontier_candidate,
        track.ttl, *track.target);
}
inline ShapeResult<Plan> plan_candidate(Data& data, Ticket ticket, std::string frontier_turn,
                                        Economics policy, SpanIndex auto& index) {
    if (!policy.valid())
        return invalid_shape_request("invalid Anthropic economic policy");
    auto read = [&](ir::Region region, bool complete) -> Lookup {
        auto result = index.latest(region, complete);
        if (auto* error = std::get_if<Failure>(&result))
            return std::move(*error);
        auto& value = std::get<0>(result);
        if (auto error = validate_lookup(value))
            return std::move(*error);
        if (value &&
            (!value->cacheable() || value->region != region || (complete && !value->complete)))
            return invalid_shape_request("Anthropic regional span lookup mismatch");
        return result;
    };
    auto stable_result = read(ir::Region::stable_system, false);
    if (auto* error = std::get_if<Failure>(&stable_result))
        return std::move(*error);
    auto stable = std::move(std::get<0>(stable_result));
    auto anchor_result = read(ir::Region::active_input, false);
    if (auto* error = std::get_if<Failure>(&anchor_result))
        return std::move(*error);
    auto anchor = std::move(std::get<0>(anchor_result));
    auto frontier_result = read(ir::Region::active_history, true);
    if (auto* error = std::get_if<Failure>(&frontier_result))
        return std::move(*error);
    auto frontier = std::move(std::get<0>(frontier_result));
    auto invalidated = invalidate(data.anchor, index);
    if (auto* error = std::get_if<Failure>(&invalidated))
        return std::move(*error);
    if (std::get<0>(invalidated)) {
        data.frontier = {};
        data.frontier_epoch.reset();
    }
    auto frontier_invalid = invalidate(data.frontier, index);
    if (auto* error = std::get_if<Failure>(&frontier_invalid))
        return std::move(*error);
    auto stable_fingerprint = stable ? stable->fingerprint : std::string{};
    if (!data.anchor.submitted) {
        if (!data.anchor_base.empty() && data.anchor_base != stable_fingerprint) {
            data.anchor = {};
            data.frontier = {};
            data.frontier_epoch.reset();
        }
        data.anchor_base = std::move(stable_fingerprint);
    }
    auto epoch =
        anchor ? std::optional(Epoch{std::move(frontier_turn), anchor->fingerprint}) : std::nullopt;
    if (data.frontier_epoch != epoch) {
        data.frontier = {};
        data.frontier_epoch = epoch;
    }
    auto stable_base = stable && stable->tokens >= policy.minimum ? stable->tokens : 0;
    Plan plan;
    plan.ticket = std::move(ticket);
    plan.estimated_prefix_tokens = std::max(tokens(anchor), tokens(frontier));
    auto a =
        evaluate(Track::anchor, Ttl::hour, {}, data.anchor, std::move(anchor), stable_base, policy);
    if (auto* error = std::get_if<Failure>(&a))
        return std::move(*error);
    plan.anchor = std::move(std::get<0>(a));
    auto f = evaluate(Track::frontier, Ttl::five_minutes, epoch, data.frontier, std::move(frontier),
                      std::max(stable_base, tokens(data.anchor.submitted)), policy);
    if (auto* error = std::get_if<Failure>(&f))
        return std::move(*error);
    plan.frontier = std::move(std::get<0>(f));
    // Portable last_decision is captured before slot scheduling.
    data.anchor.last_decision = plan.anchor.decision;
    data.frontier.last_decision = plan.frontier.decision;
    if (stable && stable->tokens >= policy.minimum)
        if (auto error = append_unique(plan.points, Label::stable, Ttl::hour, *stable))
            return std::move(*error);
    if (plan.anchor.submitted)
        if (auto error = append_unique(plan.points, Label::anchor_submitted, Ttl::hour,
                                       *plan.anchor.submitted))
            return std::move(*error);
    if (plan.frontier.submitted)
        if (auto error = append_unique(plan.points, Label::frontier_submitted, Ttl::five_minutes,
                                       *plan.frontier.submitted))
            return std::move(*error);
    if (auto error = schedule(plan.anchor, plan.points))
        return std::move(*error);
    if (auto error = schedule(plan.frontier, plan.points))
        return std::move(*error);
    std::sort(plan.points.begin(), plan.points.end(),
              [](auto const& a, auto const& b) { return a.span.position < b.span.position; });
    return plan;
}
inline ShapeStatus record_track(TrackState& state, TrackPlan const& plan, std::uint64_t sequence,
                                std::span<std::string const> applied, std::uint64_t now) {
    if (sequence <= state.last_recorded_sequence)
        return {};
    state.last_recorded_sequence = sequence;
    if (plan.candidate && plan.target &&
        std::find(applied.begin(), applied.end(), plan.target->message_id) != applied.end()) {
        if (!state.submitted || state.submitted->message_id != plan.target->message_id)
            state.submitted_at = now;
        state.submitted = plan.target;
        state.submitted_sequence = sequence;
        state.accumulated = 0;
        return {};
    }
    if (!plan.delta || !same_boundary(plan.submitted, state.submitted))
        return {};
    if (plan.delta > std::numeric_limits<std::uint64_t>::max() - state.accumulated)
        return invalid_shape_request("Anthropic accumulated token extent");
    state.accumulated += plan.delta;
    return {};
}

// A single owner-loop book. No codec or Python facade owns an independent
// mutable copy of a track. Receipts bind both scope incarnation and plan
// sequence so replacing a pending request or evicting a scope cannot cause
// an old result to settle a newly created scope.
class Book {
    struct Scope {
        Phase phase;
        Data data;
        std::optional<Plan> pending;
        std::uint64_t incarnation = 0, sequence = 0, last_success = 0, touched = 0;
    };
    std::map<ScopeKey, Scope> scopes_;
    using Age = std::pair<std::uint64_t, std::uint64_t>;
    std::map<Age, ScopeKey> age_;
    std::uint64_t next_incarnation_ = 1;
    std::size_t maximum_;
    std::uint64_t ttl_;
    template <Phase::Event Event> static void transition(Scope& scope) noexcept {
        if (!scope.phase.template dispatch<Event>())
            std::terminate(); // validated owner action, not input refusal
    }
    void touch(ScopeKey const& key, Scope& scope, std::uint64_t now) {
        age_.erase({scope.touched, scope.incarnation});
        scope.touched = now;
        age_.emplace(Age{now, scope.incarnation}, key);
    }
    void erase(typename std::map<ScopeKey, Scope>::iterator it) {
        transition<Phase::Event::Retire>(it->second);
        age_.erase({it->second.touched, it->second.incarnation});
        scopes_.erase(it);
    }
    void prune(ScopeKey const& keep, std::uint64_t now) {
        for (auto it = age_.begin(); it != age_.end();) {
            bool expired = now >= it->first.first && now - it->first.first > ttl_;
            if (!expired && scopes_.size() <= maximum_)
                break;
            auto victim = scopes_.find(it->second);
            ++it;
            if (victim == scopes_.end())
                std::terminate();
            if (victim->first != keep)
                erase(victim);
        }
    }
    Scope* find(Ticket const& ticket) noexcept {
        auto found = scopes_.find(ticket.scope);
        if (found == scopes_.end() || found->second.incarnation != ticket.incarnation ||
            found->second.sequence != ticket.sequence || !found->second.pending)
            return nullptr;
        return &found->second;
    }

  public:
    explicit Book(std::size_t maximum = 256, std::uint64_t ttl_ms = 30 * 60 * 1000)
        : maximum_(std::max<std::size_t>(1, maximum)), ttl_(ttl_ms) {}
    Book(Book const&) = delete;
    Book& operator=(Book const&) = delete;
    ShapeResult<Plan> prepare(ScopeKey key, std::string frontier_turn, Economics policy,
                              SpanIndex auto& index, std::uint64_t now) {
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
        Data candidate = fresh ? Data{} : it->second.data;
        auto value = plan_candidate(candidate, Ticket{key, incarnation, sequence},
                                    std::move(frontier_turn), policy, index);
        if (auto* error = std::get_if<Failure>(&value))
            return std::move(*error);
        auto plan = std::move(std::get<0>(value));
        if (fresh) {
            it = scopes_.try_emplace(key).first;
            it->second.incarnation = next_incarnation_++;
        }
        auto& scope = it->second;
        transition<Phase::Event::Prepare>(scope);
        scope.sequence = sequence;
        scope.data = std::move(candidate);
        scope.pending = plan;
        touch(key, scope, now);
        prune(key, now);
        return plan;
    }
    Settlement admit(Ticket const& ticket) noexcept {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        if (scope->phase.state() != Phase::State::Prepared)
            return Settlement::wrong_phase;
        transition<Phase::Event::Admit>(*scope);
        return Settlement::accepted;
    }
    Settlement join(Ticket const& ticket) noexcept {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        if (scope->phase.state() != Phase::State::Submitted)
            return Settlement::wrong_phase;
        transition<Phase::Event::Join>(*scope);
        return Settlement::accepted;
    }
    ShapeResult<Settlement> succeed(Ticket const& ticket, std::span<std::string const> applied,
                                    std::uint64_t now) {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        if (scope->phase.state() != Phase::State::Joined)
            return Settlement::wrong_phase;
        if (now < scope->touched || applied.size() > 4)
            return Settlement::invalid_receipt;
        auto const& plan = *scope->pending;
        for (std::size_t i = 0; i < applied.size(); ++i) {
            if (std::find(applied.begin(), applied.begin() + static_cast<std::ptrdiff_t>(i),
                          applied[i]) != applied.begin() + static_cast<std::ptrdiff_t>(i) ||
                std::none_of(plan.points.begin(), plan.points.end(), [&](auto const& point) {
                    return point.span.message_id == applied[i] && point.span.target;
                }))
                return Settlement::invalid_receipt;
        }
        auto candidate = scope->data;
        if (auto error = record_track(candidate.anchor, plan.anchor, ticket.sequence, applied, now))
            return std::move(*error);
        if (plan.frontier.epoch == candidate.frontier_epoch)
            if (auto error =
                    record_track(candidate.frontier, plan.frontier, ticket.sequence, applied, now))
                return std::move(*error);
        transition<Phase::Event::Succeed>(*scope);
        scope->data = std::move(candidate);
        scope->last_success = ticket.sequence;
        scope->pending.reset();
        touch(ticket.scope, *scope, now);
        prune(ticket.scope, now);
        return Settlement::accepted;
    }
    Settlement fail(Ticket const& ticket) noexcept {
        auto* scope = find(ticket);
        if (!scope)
            return Settlement::stale;
        auto phase = scope->phase.state();
        if (phase != Phase::State::Prepared && phase != Phase::State::Submitted &&
            phase != Phase::State::Joined)
            return Settlement::wrong_phase;
        transition<Phase::Event::Fail>(*scope);
        scope->pending.reset();
        return Settlement::accepted;
    }
    bool retire(ScopeKey const& key) {
        auto found = scopes_.find(key);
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
    [[nodiscard]] std::optional<LedgerObservation> observe(Ticket const& ticket,
                                                           std::uint64_t now) const noexcept {
        auto found = scopes_.find(ticket.scope);
        if (found == scopes_.end() || found->second.incarnation != ticket.incarnation ||
            found->second.sequence != ticket.sequence || now < found->second.touched)
            return {};
        auto const& value = found->second;
        auto track = [](TrackState const& state) {
            return TrackObservation{bool(state.submitted),    tokens(state.submitted),
                                    state.accumulated,        state.submitted_at,
                                    state.submitted_sequence, state.last_recorded_sequence};
        };
        return LedgerObservation{now, value.last_success, track(value.data.anchor),
                                 track(value.data.frontier)};
    }
    [[nodiscard]] std::optional<Snapshot> snapshot(ScopeKey const& key) const {
        auto it = scopes_.find(key);
        if (it == scopes_.end())
            return {};
        auto const& scope = it->second;
        return Snapshot{scope.incarnation, scope.sequence, scope.last_success, scope.phase.state(),
                        scope.data};
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return scopes_.size();
    }
};
}
