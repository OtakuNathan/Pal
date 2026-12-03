#pragma once
#include "pal_native/model_host_values.hpp"
#include "compact_admission.hpp"
#include "compact_replay.hpp"
#include "replay_guard.hpp"
#include <map>

namespace pal::native_v1::model::compact {
class Attempts {
  struct Entry {
    std::string endpoint;
    ir::RequestRef::Identity source;
    Admission admission;
    std::optional<CountTerms> active;
    bool submitting = false;
    bool has_pending;
    bool source_described = false;
    std::optional<ir::RequestRef::Identity> pending;
    std::optional<MarkerRoute> route;
    std::optional<std::string> base;
    std::optional<CompactionEvidence> evidence;
    replay::CompactMarkerPin marker;
    replay::CompactOutputPin output;
    std::optional<Tokens> successor_count;
    Entry(CompactStart input)
        : endpoint(std::move(input.seed.endpoint)), source(input.seed.right.identity()),
          admission({input.seed.compact_facts.window}, {input.seed.compact_facts.maximum}, {input.seed.compact_facts.standard}, input.pending, input.tail),
          has_pending(input.pending), route(std::move(input.replay)), base(route ? marker_base(input.seed.right->policy.thinking_level) : std::nullopt) {}
  };
  std::map<std::uint64_t, Entry> entries_;
  std::uint64_t next_ = 1;
  std::size_t capacity_;

  static Failure stale(Extent extent = Extent::not_submitted) {
    return host_failure(FailureKind::invalid_request, extent, "stale or out-of-order compact count");
  }

public:
  explicit Attempts(std::size_t capacity) : capacity_(capacity) {}
  CompactStarted begin(CompactStart input) {
    if(!input.seed.right || input.seed.endpoint.empty()) return stale();
    if(input.replay && (input.replay->model.empty() || input.replay->origin.empty() || input.replay->adapter.empty() || !input.replay->decimals ||
                        !input.seed.right->model_hint || *input.seed.right->model_hint != input.replay->model))
      return host_failure(FailureKind::invalid_request, Extent::not_submitted, "compact replay route does not match measured source");
    if(!next_ || entries_.size() >= capacity_) return host_failure(FailureKind::unavailable, Extent::not_submitted, "native compact attempt capacity");
    auto number = next_++;
    entries_.try_emplace(number, std::move(input));
    return AttemptId{number};
  }

  using Preparation = std::variant<CountTerms, CountReceipt, Failure>;
  Preparation prepare(AttemptId id, CountStage stage, budget::GenerateSeed const& seed) {
    auto found = entries_.find(id.value);
    if(found == entries_.end()) return stale();
    auto& entry = found->second;
    if(!seed.right || seed.endpoint != entry.endpoint || entry.active || entry.submitting || !entry.admission.awaits(stage)) return stale();
    if(entry.route && (!seed.right->model_hint || *seed.right->model_hint != entry.route->model)) return stale();
    if(stage == CountStage::source && !entry.source.matches(seed.right)) return stale();
    if(stage == CountStage::pending) {
      entry.pending.emplace(seed.right.identity());
      auto step = entry.admission.pending({seed.compact_facts.estimate}, {seed.compact_facts.target});
      if(step.action != Action::count_pending) return CountReceipt{step};
    }
    CountTerms terms{id, stage, seed.compact_facts.target};
    entry.active = terms;
    return terms;
  }

  std::variant<CountReceipt, Failure> settle(CountTerms terms, Tokens count, Extent extent) noexcept {
    auto found = entries_.find(terms.attempt.value);
    if(found == entries_.end()) return stale(extent);
    auto& entry = found->second;
    if(!entry.active || entry.active->stage != terms.stage || entry.active->target != terms.target) return stale(extent);
    entry.active.reset();
    switch(terms.stage) {
    case CountStage::source:
      return CountReceipt{entry.admission.source({count}, {terms.target}), count};
    case CountStage::pending:
      return CountReceipt{entry.admission.pending_count({count}), count};
    case CountStage::successor: {
      auto step = entry.admission.successor_count({count}, {terms.target});
      if(entry.route && step.action == Action::check_binding) entry.successor_count = count;
      return CountReceipt{step, count};
    }
    }
    return stale(extent);
  }
  struct Description {
    Step step;
    bool retained = false;
  };
  Description authorize(AttemptId id, OwnedOp operation, budget::GenerateSeed const& seed, CompactionEvidence& evidence) noexcept {
    const Step refused{Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto found = entries_.find(id.value);
    if(found == entries_.end()) return {refused};
    auto& entry = found->second;
    if(entry.active || entry.submitting || seed.endpoint != entry.endpoint || !entry.admission.describing()) return {refused};
    bool source = operation == OwnedOp::describe_source;
    if(source) {
      if(entry.source_described || !entry.source.matches(seed.right)) return {refused};
      entry.source_described = true;
      if(entry.has_pending) {
        if(entry.route) entry.evidence.emplace(std::move(evidence));
        return {{Action::describe}, bool(entry.route)};
      }
    } else if(operation != OwnedOp::describe_pending || !entry.has_pending || !entry.source_described || !entry.pending || !entry.pending->matches(seed.right))
      return {refused};
    if(entry.route) {
      if(!source && !entry.evidence) return {refused};
      auto marker = source ? seal_evidence(std::move(evidence), {}, *entry.route, entry.endpoint, entry.base)
                           : seal_evidence(std::move(*entry.evidence), std::move(evidence), *entry.route, entry.endpoint, entry.base);
      entry.evidence.reset();
      if(auto* pin = std::get_if<replay::CompactMarkerPin>(&marker)) entry.marker = std::move(*pin);
      else return {{Action::refused, 0, "invalid native compact replay evidence"}, true};
    }
    return {entry.admission.described(), bool(entry.route)};
  }
  Step reserve_submission(AttemptId id, budget::GenerateSeed const& seed) noexcept {
    auto found = entries_.find(id.value);
    if(found == entries_.end()) return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto& entry = found->second;
    if(entry.active || entry.submitting || !entry.source_described || seed.endpoint != entry.endpoint || !entry.source.matches(seed.right))
      return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    if(entry.route && !entry.marker.value) return {Action::refused, 0, "native compact marker unavailable"};
    auto step = entry.admission.submission_target();
    if(step.action == Action::submit) entry.submitting = true;
    return step;
  }
  struct Submission {
    Step step;
    replay::CompactMarkerPin marker{};
    replay::CompactOutputPin output{};
  };
  Submission settle_submission(AttemptId id, CompactionProposal& proposal) noexcept {
    auto found = entries_.find(id.value);
    if(found == entries_.end() || !found->second.submitting) return {{Action::refused, 0, "Compact admission received an out-of-order receipt"}};
    auto& entry = found->second;
    entry.submitting = false;
    if(entry.route) {
      if(!entry.marker.value || !replay::window_output(proposal.output)) return {{Action::refused, 0, "invalid native compact proposal"}};
      entry.output = replay::CompactOutputPin{std::make_shared<const ir::Json>(std::move(proposal.output))};
    }
    auto step = entry.admission.submitted();
    if(step.action != Action::verify_successor) return {step};
    return {step, entry.marker, entry.output};
  }
  bool verifies_successor(AttemptId id, ir::RequestRef const& request) const {
    auto found = entries_.find(id.value);
    if(found == entries_.end()) return false;
    auto const& entry = found->second;
    return !entry.route || (entry.admission.awaits(CountStage::successor) && matches_successor(request, entry.marker, entry.output));
  }
  ReplayCompleted complete_replay(CompleteReplay input) noexcept {
    auto found = entries_.find(input.attempt.value);
    if(found == entries_.end() || found->second.active || found->second.submitting)
      return Step{Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto& entry = found->second;
    if(!entry.route || !entry.marker.value || !entry.output.value || !entry.successor_count)
      return Step{Action::refused, 0, "Compact admission received an out-of-order receipt"};
    if(!input.same_adapter) return entry.admission.binding(false);
    auto bound = bind_marker(entry.marker, *entry.successor_count);
    if(auto* failure = std::get_if<Failure>(&bound)) return std::move(*failure);
    auto step = entry.admission.binding(true);
    if(step.action != Action::complete) return step;
    auto marker = std::move(std::get<replay::CompactMarkerPin>(bound));
    entries_.erase(found);
    return marker;
  }
  Step control(Control input) noexcept {
    auto found = entries_.find(input.attempt.value);
    if(found == entries_.end() || (found->second.active || found->second.submitting))
      return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto& admission = found->second.admission;
    switch(input.action) {
    case ControlAction::described:
    case ControlAction::submitted:
    case ControlAction::check_binding:
      return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    case ControlAction::complete_binding: {
      if(found->second.route) return {Action::refused, 0, "native compact replay requires owned completion"};
      auto step = admission.binding(input.same_adapter);
      if(step.action == Action::complete) entries_.erase(found);
      return step;
    }
    }
    return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
  }
  FailureDisposition finish(Finish input) noexcept {
    auto found = entries_.find(input.attempt.value);
    if(found == entries_.end()) return FailureDisposition::invalid;
    auto result = found->second.admission.failed(input.possibly_submitted);
    entries_.erase(found);
    return result;
  }
  void clear() noexcept { entries_.clear(); }
};
}
