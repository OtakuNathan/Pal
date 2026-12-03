#pragma once
#include "pal_native/model_host_port.hpp"
#include "../history/compact_preamble.hpp"
#include "../model/compact_admission.hpp"
#include "../model/request_policy.hpp"
#include <Python.h>
namespace portal::pal_live {
class CompactAdmission : public ::pal::native_v1::model::compact::Admission {
public:
  using Admission::Admission;
};
struct CompactEvidenceOpening {
  ::pal::native_v1::model::HostAuxResult result;
};
// The same immutable prefix is retained by evidence and a sealed marker.
struct CompactPrefixView {
  std::shared_ptr<const ::pal::native_v1::ir::Json> value;
};
inline std::string read_compact_prefix(CompactPrefixView prefix) { return prefix.value->dump(); }
inline bool select_compact_prefix(CompactPrefixView source, CompactPrefixView successor) {
  auto decimal = [](std::uint32_t cp) { return Py_UNICODE_ISDECIMAL(cp); };
  return ::pal::native_v1::history::compact_preamble::covers_successor(*source.value, *successor.value, decimal);
}
struct CompactMarkerFacts {
  std::string endpoint, model, origin, adapter;
  std::optional<std::string> base, effective;
};
using CompactMarkerPin = ::pal::native_v1::model::replay::CompactMarkerPin;
using CompactMarkerResult = std::variant<CompactMarkerPin, ::pal::native_v1::model::Failure>;
inline CompactMarkerResult seal_compact_marker(CompactPrefixView source, CompactPrefixView successor, CompactMarkerFacts facts) {
  namespace m = ::pal::native_v1::model;
  using Json = ::pal::native_v1::ir::Json;
  if(!source.value || !successor.value || !source.value->is_array() || !successor.value->is_array() || facts.endpoint.empty() || facts.model.empty() ||
     facts.origin.empty() || facts.adapter.empty())
    return m::host_failure(m::FailureKind::invalid_request, m::Extent::not_submitted, "invalid compact marker facts");
  if(source.value != successor.value && select_compact_prefix(source, successor)) source = std::move(successor);
  Json fields{{"version", 1}, {"origin", facts.origin}, {"covered_prefix", Json::array()}, {"adapter", std::move(facts.adapter)}};
  if(facts.base && facts.effective)
    fields["pal_effort_pin"] = Json{{"endpoint_id", facts.endpoint},   {"model_id", facts.model},        {"route_origin", std::move(facts.origin)},
                                    {"wire_shape", "openai_response"}, {"base", std::move(*facts.base)}, {"effective", std::move(*facts.effective)}};
  return CompactMarkerPin{std::make_shared<const m::replay::CompactMarkerData>(
      m::replay::CompactMarkerData{std::move(facts.endpoint), std::move(facts.model), std::move(fields), std::move(source.value)})};
}
inline CompactMarkerResult bound_compact_marker(CompactMarkerPin marker, ::pal::native_v1::model::compact::TokenCount count) {
  namespace m = ::pal::native_v1::model;
  if(!marker.value || marker.value->fields.contains("input_token_upper_bound"))
    return m::host_failure(m::FailureKind::invalid_request, m::Extent::not_submitted, "compact marker already bound or missing");
  auto data = *marker.value;
  data.fields["input_token_upper_bound"] = count.value;
  return CompactMarkerPin{std::make_shared<const m::replay::CompactMarkerData>(std::move(data))};
}
inline std::string read_compact_marker_fields(CompactMarkerPin marker) { return marker.value->fields.dump(); }
inline std::string read_compact_marker_prefix(CompactMarkerPin marker) { return marker.value->prefix->dump(); }
class ModelHost {
  using Lane = ::pal::native_v1::model::ModelHostPort;
  struct Unlock {
    PyThreadState* state = PyEval_SaveThread();
    ~Unlock() { PyEval_RestoreThread(state); }
  };
  std::unique_ptr<Lane> lane_;

public:
  explicit ModelHost(unsigned capacity) : lane_(std::make_unique<Lane>(capacity)) {}
  ~ModelHost() {
    Unlock unlock;
    lane_.reset();
  }
  auto status() const noexcept { return lane_->status(); }
  auto mount(::pal::native_v1::model::MountInput value) noexcept {
    Unlock unlock;
    return lane_->mount(std::move(value));
  }
  auto retire(std::string endpoint) noexcept {
    Unlock unlock;
    return lane_->retire(std::move(endpoint));
  }
  auto retain(::pal::native_v1::model::EndpointIds value) noexcept {
    Unlock unlock;
    return lane_->retain(std::move(value));
  }
  auto shutdown() noexcept {
    Unlock unlock;
    return lane_->shutdown();
  }
  auto prepare_left(::pal::native_v1::model::LeftUpdate value) noexcept {
    Unlock unlock;
    return lane_->prepare_left(std::move(value));
  }
  auto synchronize_left(::pal::native_v1::model::LeftSync value) noexcept {
    Unlock unlock;
    return lane_->synchronize_left(std::move(value));
  }
  auto measure_budget(::pal::native_v1::model::budget::Input value) noexcept {
    Unlock unlock;
    return lane_->measure_budget(std::move(value));
  }
  ::pal::native_v1::model::budget::Planned plan_budget(::pal::native_v1::model::budget::PlanningInput value) noexcept {
    Unlock unlock;
    return lane_->plan_budget(std::move(value));
  }
  auto plan_count_request(::pal::native_v1::model::budget::PlanningInput value) noexcept {
    Unlock unlock;
    return lane_->plan_count_request(std::move(value));
  }
  auto begin_compact(::pal::native_v1::model::CompactStart value) noexcept {
    Unlock unlock;
    return lane_->begin_compact(std::move(value));
  }
  CompactEvidenceOpening open_owned_compact(::pal::native_v1::model::OwnedCompactOpening value) noexcept {
    Unlock unlock;
    return {lane_->open_owned_compact(std::move(value))};
  }
  auto open_compact_count(::pal::native_v1::model::CompactCountOpening value) noexcept {
    Unlock unlock;
    return lane_->open_compact_count(std::move(value));
  }
  auto control_compact(::pal::native_v1::model::compact::Control value) noexcept {
    Unlock unlock;
    return lane_->control_compact(value);
  }
  auto finish_compact(::pal::native_v1::model::compact::Finish value) noexcept {
    Unlock unlock;
    return lane_->finish_compact(value);
  }
  auto open_source_price(::pal::native_v1::model::GenerateOpening value) noexcept {
    Unlock unlock;
    return lane_->open_source_price(std::move(value));
  }
  auto open_retained_count(::pal::native_v1::model::RetainedCount value) noexcept {
    Unlock unlock;
    return lane_->open_retained_count(std::move(value));
  }
  auto remember_budget(::pal::native_v1::model::budget::Remember value) noexcept {
    Unlock unlock;
    return lane_->remember_budget(std::move(value));
  }
  auto plan_generation_budget(::pal::native_v1::model::budget::PlanningInput value) noexcept {
    Unlock unlock;
    return lane_->plan_generation_budget(std::move(value));
  }
  auto remember_usage(::pal::native_v1::model::budget::RememberUsage value) noexcept {
    Unlock unlock;
    return lane_->remember_usage(std::move(value));
  }
  auto prepare_compact_generation(::pal::native_v1::model::PrepareCompactGeneration value) noexcept {
    Unlock unlock;
    return lane_->prepare_compact_generation(std::move(value));
  }
  auto prepare_generation(::pal::native_v1::model::budget::PrepareGeneration value) noexcept {
    Unlock unlock;
    return lane_->prepare_generation(std::move(value));
  }
  auto generate_retained(::pal::native_v1::model::RetainedGenerate value) noexcept {
    Unlock unlock;
    return lane_->generate_retained(std::move(value));
  }
  auto forget_left(::pal::native_v1::model::LeftAccess value) noexcept {
    Unlock unlock;
    return lane_->forget_left(std::move(value));
  }
  auto generate(::pal::native_v1::model::HostGenerate value) noexcept {
    Unlock unlock;
    return lane_->generate(std::move(value));
  }
  CompactEvidenceOpening describe_retained_input(::pal::native_v1::model::GenerateOpening opening) noexcept {
    using namespace ::pal::native_v1::model;
    Unlock unlock;
    return {lane_->prepare_retained_aux({std::move(opening), AuxKind::describe_compact, CountMode::generation, 0})};
  }
  auto prepare_retained_aux(::pal::native_v1::model::RetainedAux value) noexcept {
    Unlock unlock;
    return lane_->prepare_retained_aux(std::move(value));
  }
  auto prepare_aux(::pal::native_v1::model::HostAux value) noexcept {
    Unlock unlock;
    return lane_->prepare_aux(std::move(value));
  }
  auto prepare_budget_count(::pal::native_v1::model::HostBudgetCount value) noexcept {
    Unlock unlock;
    return lane_->prepare_budget_count(std::move(value));
  }
  auto begin_poll(::pal::native_v1::model::HostNumber number) noexcept {
    Unlock unlock;
    return lane_->begin_poll(number);
  }
  auto take_poll(::pal::native_v1::model::PollKey value) noexcept {
    Unlock unlock;
    return lane_->take_observed_poll(value);
  }
  auto close_poll(::pal::native_v1::model::HostNumber number) noexcept {
    Unlock unlock;
    return lane_->close_poll(number);
  }
  auto next(::pal::native_v1::model::HostNumber value) noexcept {
    Unlock unlock;
    return lane_->next_observed(value);
  }
  auto cancel(::pal::native_v1::model::HostNumber value) noexcept {
    Unlock unlock;
    return lane_->cancel(value);
  }
  auto close_stream(::pal::native_v1::model::HostNumber value) noexcept {
    Unlock unlock;
    return lane_->close(value);
  }
  auto count(::pal::native_v1::model::HostRequest value) noexcept {
    Unlock unlock;
    return lane_->count(std::move(value));
  }
  auto compact(::pal::native_v1::model::HostCompact value) noexcept {
    Unlock unlock;
    return lane_->compact(std::move(value));
  }
};
}
