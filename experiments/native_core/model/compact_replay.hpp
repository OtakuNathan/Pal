#pragma once
#include "pal_native/model_host_values.hpp"
#include "../history/compact_preamble.hpp"
#include <array>
#include <algorithm>

namespace pal::native_v1::model::compact {
inline std::optional<std::string> marker_base(std::optional<ir::Thinking> level) {
  constexpr std::array<std::string_view, 7> names{"off", "minimal", "low", "medium", "high", "xhigh", "max"};
  if(!level || static_cast<unsigned>(*level) >= names.size()) return {};
  return std::string(names[static_cast<unsigned>(*level)]);
}
inline bool decimal(DecimalRanges const& ranges, std::uint32_t code) noexcept {
  auto found = std::upper_bound(ranges.begin(), ranges.end(), code, [](auto value, auto const& range) { return value < range.first; });
  return found != ranges.begin() && code <= std::prev(found)->second;
}
inline MarkerResult seal_marker(std::shared_ptr<const ir::Json> prefix, MarkerFacts facts) {
  if(!prefix || !prefix->is_array() || facts.endpoint.empty() || facts.model.empty() || facts.origin.empty() || facts.adapter.empty())
    return host_failure(FailureKind::invalid_request, Extent::not_submitted, "invalid compact marker facts");
  using Json = ir::Json;
  Json fields{{"version", 1}, {"origin", facts.origin}, {"covered_prefix", Json::array()}, {"adapter", std::move(facts.adapter)}};
  if(facts.base && facts.effective)
    fields["pal_effort_pin"] = Json{{"endpoint_id", facts.endpoint},   {"model_id", facts.model},        {"route_origin", std::move(facts.origin)},
                                    {"wire_shape", "openai_response"}, {"base", std::move(*facts.base)}, {"effective", std::move(*facts.effective)}};
  return replay::CompactMarkerPin{std::make_shared<const replay::CompactMarkerData>(
      replay::CompactMarkerData{std::move(facts.endpoint), std::move(facts.model), std::move(fields), std::move(prefix)})};
}
inline MarkerResult bind_marker(replay::CompactMarkerPin marker, Tokens count) {
  if(!marker.value || marker.value->fields.contains("input_token_upper_bound"))
    return host_failure(FailureKind::invalid_request, Extent::not_submitted, "compact marker already bound or missing");
  auto data = *marker.value;
  data.fields["input_token_upper_bound"] = count;
  return replay::CompactMarkerPin{std::make_shared<const replay::CompactMarkerData>(std::move(data))};
}
inline MarkerResult seal_evidence(CompactionEvidence source, std::optional<CompactionEvidence> successor, MarkerRoute route, std::string endpoint,
                                  std::optional<std::string> base) {
  if(!route.decimals || !source.covered_prefix.is_array() || (successor && !successor->covered_prefix.is_array()))
    return host_failure(FailureKind::invalid_request, Extent::not_submitted, "invalid compact marker evidence");
  if(successor && history::compact_preamble::covers_successor(source.covered_prefix, successor->covered_prefix,
                                                              [&](std::uint32_t cp) { return decimal(*route.decimals, cp); }))
    source.covered_prefix = std::move(successor->covered_prefix);
  return seal_marker(
      std::make_shared<const ir::Json>(std::move(source.covered_prefix)),
      {std::move(endpoint), std::move(route.model), std::move(route.origin), std::move(route.adapter), std::move(base), std::move(source.effective_effort)});
}
inline bool matches_replay(ir::MessageView message, replay::CompactMarkerPin const& marker, replay::CompactOutputPin const& output) {
  if(!marker.value || !marker.value->prefix || !output.value || message.role != ir::Role::assistant || message.semantic_kind != "conversation_continuity" ||
     !message.parts.empty() || !message.replay || message.replay->source_payload)
    return false;
  auto const& replay = *message.replay;
  auto const& expected = *marker.value;
  if(replay.shape.value != "openai_response" || replay.endpoint_id != expected.endpoint || replay.model_id != expected.model || !replay.payload.is_object() ||
     replay.payload.size() != 2)
    return false;
  auto fields = replay.payload.find("_pal_compaction"), body = replay.payload.find("output");
  if(fields == replay.payload.end() || !fields->is_object() || fields->size() != expected.fields.size() || body == replay.payload.end() ||
     *body != *output.value)
    return false;
  for(auto it = expected.fields.begin(); it != expected.fields.end(); ++it) {
    auto found = fields->find(it.key());
    if(found == fields->end() || *found != (it.key() == "covered_prefix" ? *expected.prefix : it.value())) return false;
  }
  return true;
}
inline bool matches_successor(ir::RequestRef const& request, replay::CompactMarkerPin const& marker, replay::CompactOutputPin const& output) {
  if(!request || !request->messages) return false;
  auto inspect = [&](ir::MessageRange messages) -> std::optional<bool> {
    for(auto message : messages) {
      if(message.role == ir::Role::system || message.role == ir::Role::developer) continue;
      return matches_replay(message, marker, output);
    }
    return {};
  };
  if(request->frozen_input)
    for(auto slice : request->frozen_input->slices())
      if(auto found = inspect(slice.messages())) return *found;
  return inspect(ir::MessageRange(*request->messages)).value_or(false);
}

}
