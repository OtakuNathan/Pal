#pragma once
#include "responses_usage.hpp"
#include "wire_identity.hpp"

namespace pal::native_v1::model::shapes {

// Provider reporting is independent of semantic/replay admission. A
// malformed response can still have observed billable provider facts.
// Shape code supplies the frame's identity-object and terminal predicates;
// this owner retains only normalized counters and bounded diagnostics.
class ProviderReporting {
  ResponsesUsage usage_;
  ProviderResponseEvidence evidence_;
  std::optional<std::uint64_t> sequence_;
  bool changed_ = false;

  void identity_fact(std::string_view value, std::optional<std::string>& slot) {
    auto first = value.find_first_not_of(" \t\r\n\v\f");
    if(first == value.npos) return;
    value = value.substr(first, value.find_last_not_of(" \t\r\n\v\f") - first + 1);
    if(!slot || *slot != value) {
      slot = std::string(value);
      changed_ = true;
    }
  }

public:
  bool admit(ir::Json const& value) noexcept {
    std::uint64_t number;
    if(value.is_number_unsigned()) number = value.get<std::uint64_t>();
    else if(value.is_number_integer()) {
      auto signed_number = value.get<std::int64_t>();
      if(signed_number < 0) return false;
      number = static_cast<std::uint64_t>(signed_number);
    } else if(value.is_boolean()) number = value.get<bool>() ? 1 : 0;
    else return true;
    if(sequence_ && number <= *sequence_) return false;
    sequence_ = number;
    return true;
  }
  void begin_frame() noexcept { changed_ = false; }
  bool changed() const noexcept { return changed_; }
  void identity(ProviderIdentity const& value) {
    identity_fact(value.generation, evidence_.generation_id);
    identity_fact(value.model, evidence_.returned_model);
    identity_fact(value.provider, evidence_.actual_provider);
    identity_fact(value.tier, evidence_.service_tier);
  }
  void report(ir::Json const& counters, ir::Json const& diagnostics, bool terminal) {
    if(counters.is_object()) {
      usage_.observe(counters, terminal);
      evidence_.usage = usage_.snapshot();
      changed_ = true;
    }
    if(diagnostics.is_object()) {
      ir::Json safe = ir::Json::object();
      for(auto key : {"type", "reason", "comparison_response_id"})
        if(auto found = diagnostics.find(key); found != diagnostics.end()) safe[key] = *found;
      evidence_.cache_diagnostics = std::move(safe);
      changed_ = true;
    }
  }
  void object(ir::Json const& value, bool terminal, bool identity_object) {
    if(!value.is_object()) return;
    if(identity_object) {
      auto read = [&](char const* key, std::optional<std::string>& slot) {
        if(auto field = value.find(key); field != value.end() && field->is_string()) identity_fact(field->get_ref<std::string const&>(), slot);
      };
      read("id", evidence_.generation_id);
      read("model", evidence_.returned_model);
      read("provider", evidence_.actual_provider);
      read("service_tier", evidence_.service_tier);
    }
    static const ir::Json absent;
    auto counters = value.find("usage"), diagnostics = value.find("prompt_cache_diagnostics");
    report(counters == value.end() ? absent : *counters, diagnostics == value.end() ? absent : *diagnostics, terminal);
  }
  ProviderIdentity reported_identity() const {
    return {evidence_.generation_id.value_or(""), evidence_.returned_model.value_or(""), evidence_.service_tier.value_or(""),
            evidence_.actual_provider.value_or("")};
  }
  ir::Usage usage() const { return usage_.snapshot(); }
  ProviderResponseEvidence facts() const { return evidence_; }
  ProviderResponseEvidence take() noexcept { return std::move(evidence_); }
  Failure failed(Failure error) {
    error.evidence = take();
    return error;
  }
};
} // namespace pal::native_v1::model::shapes
