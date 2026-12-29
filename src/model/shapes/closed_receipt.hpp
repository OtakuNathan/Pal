#pragma once
#include <pal_native/closed_receipt.hpp>

namespace pal::native_v1::model::closed_receipt {
inline bool supported(ir::Message const* msg) {
  if(msg->replay || msg->state != ir::State::complete || msg->parts.empty()) return false;
  switch(msg->role) {
  case ir::Role::user:
    return msg->parts.size() == 1 && std::holds_alternative<ir::Text>(msg->parts.front());
  case ir::Role::assistant:
  case ir::Role::tool:
    for(auto part = msg->parts.begin(); part != msg->parts.end(); ++part) {
      if(msg->role == ir::Role::tool) {
        if(!std::holds_alternative<ir::ToolResult>(*part)) return false;
      } else if(!std::holds_alternative<ir::Text>(*part) && !std::holds_alternative<ir::ToolCall>(*part)) return false;
    }
    return true;
  default:
    return false;
  }
}
template <class Shape, Layout layout> Result encode(ir::MessageBatch source, std::size_t previous_items, IoPort<WireStorage> port) noexcept {
  if(!port.get() || !port.get()->observes_runs()) return Refusal::freeze;

  EndpointConfig config{};
  typename Shape::ProjectionState state{};
  auto* lane = [](typename Shape::ProjectionState* projection) {
    if constexpr(layout == Layout::responses) return &projection->input;
    else if constexpr(layout == Layout::interactions) return &projection->steps;
    else return &projection->messages;
  }(&state);
  lane->frozen_items = previous_items;
  if(!source || source->empty()) return Refusal::unsupported;
  if(source->front().role != ir::Role::user || source->back().role != ir::Role::assistant) return Refusal::unsupported;
  std::vector<std::size_t> spans;
  spans.reserve(source->size());
  for(std::size_t i = 0; i < source->size(); ++i) {
    if(!supported(&source->at(i))) return Refusal::unsupported;
    // For these layouts accept text before calls only.
    if(source->at(i).role == ir::Role::assistant) {
      auto* parts = &source->at(i).parts;
      for(std::size_t k = 0; k < parts->size(); ++k)
        if(auto* text = std::get_if<ir::Text>(&parts->at(k)); text && (k || text->text.empty())) return Refusal::unsupported;
    }
    auto slice = ir::MessageSlice::select(source, i, 1);
    auto* selected = std::get_if<ir::MessageSlice>(&slice);
    auto start = lane->tail.size();
    if(!selected || Shape::append_projection(&config, &state, selected->view().messages())) return Refusal::projection;
    if(lane->tail.size() <= start) return Refusal::unsupported;
    spans.push_back(lane->tail.size());
  }
  if constexpr(layout == Layout::messages) {
    // Last assistant row remains open in the general cache. V1 is only
    // valid with a next-user fence, so the terminal row may be sealed.
    if(state.economic || !state.system.empty() || lane->tail.back().at("role") != "assistant" || lane->freeze(port.get(), false, false)) return Refusal::freeze;
  } else if(Shape::freeze_projection(&state, port.get(), false)) return Refusal::freeze;
  if(lane->frozen.size() != 1 || lane->frozen_items < previous_items || lane->frozen_items - previous_items != spans.back()) return Refusal::freeze;
  return Run{transfer::move(spans)};
}
template <class Shape, Layout layout> Image const* descriptor() noexcept {
  static constexpr Image image{abi, sizeof(Image), Shape::shape, layout, encode<Shape, layout>};
  return &image;
}
}
