#pragma once
#include "pal_native/model_host_values.hpp"
#include "compact_admission.hpp"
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
    Entry(CompactStart input)
        : endpoint(std::move(input.seed.endpoint)), source(input.seed.right.identity()),
          admission({input.seed.compact_facts.window}, {input.seed.compact_facts.maximum}, {input.seed.compact_facts.standard}, input.pending, input.tail),
          has_pending(input.pending) {}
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
    case CountStage::successor:
      return CountReceipt{entry.admission.successor_count({count}, {terms.target}), count};
    }
    return stale(extent);
  }
  Step authorize(AttemptId id, OwnedOp operation, budget::GenerateSeed const& seed) noexcept {
    const Step refused{Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto found = entries_.find(id.value);
    if(found == entries_.end()) return refused;
    auto& entry = found->second;
    if(entry.active || entry.submitting || seed.endpoint != entry.endpoint || !entry.admission.describing()) return refused;
    if(operation == OwnedOp::describe_source) {
      if(entry.source_described || !entry.source.matches(seed.right)) return refused;
      entry.source_described = true;
      if(entry.has_pending) return {Action::describe};
    } else if(operation != OwnedOp::describe_pending || !entry.has_pending || !entry.source_described || !entry.pending || !entry.pending->matches(seed.right))
      return refused;
    return entry.admission.described();
  }
  Step reserve_submission(AttemptId id, budget::GenerateSeed const& seed) noexcept {
    auto found = entries_.find(id.value);
    if(found == entries_.end()) return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto& entry = found->second;
    if(entry.active || entry.submitting || !entry.source_described || seed.endpoint != entry.endpoint || !entry.source.matches(seed.right))
      return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto step = entry.admission.submission_target();
    if(step.action == Action::submit) entry.submitting = true;
    return step;
  }
  Step settle_submission(AttemptId id) noexcept {
    auto found = entries_.find(id.value);
    if(found == entries_.end() || !found->second.submitting) return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto& entry = found->second;
    entry.submitting = false;
    return entry.admission.submitted();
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
