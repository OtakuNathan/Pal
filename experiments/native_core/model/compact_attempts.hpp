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
    Entry(CompactStart input)
        : endpoint(std::move(input.seed.endpoint)), source(input.seed.right.identity()),
          admission({input.seed.compact_facts.window}, {input.seed.compact_facts.maximum}, {input.seed.compact_facts.standard}, input.pending, input.tail) {}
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
    if(!seed.right || seed.endpoint != entry.endpoint || entry.active || !entry.admission.awaits(stage)) return stale();
    if(stage == CountStage::source && !entry.source.matches(seed.right)) return stale();
    if(stage == CountStage::pending) {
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
  Step control(Control input) noexcept {
    auto found = entries_.find(input.attempt.value);
    if(found == entries_.end() || found->second.active) return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    auto& admission = found->second.admission;
    switch(input.action) {
    case ControlAction::described:
      return admission.described();
    case ControlAction::submitted:
      return admission.submitted();
    case ControlAction::check_binding:
      return admission.binding(input.same_adapter);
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
