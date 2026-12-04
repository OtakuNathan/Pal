#pragma once
#include "marker_digest.hpp"
#include "frozen_projection.hpp"
#include <map>

namespace pal::native_v1::model::shapes {
// Provider-neutral proof coordinates, plus shape-owned zero-copy wire
// offsets. A frozen segment is immutable and shared only by projection
// snapshots; it never owns parent authority or mutable model state.
struct InteractionPoint {
  ParentCoordinate coordinate;
  std::optional<std::pair<std::size_t, std::size_t>> cut;
};
using InteractionPoints = std::map<std::string, InteractionPoint, std::less<>>;
struct InteractionLineage {
  CacheDigest input, system;
  bool system_seen = false;
  std::size_t items = 0;
  std::vector<std::shared_ptr<const InteractionPoints>> frozen_points;
  std::vector<InteractionPoint> tail_points;

  bool initialize() noexcept { return input.initialize() && system.initialize(); }
  ShapeStatus append_system(std::string_view text) {
    if((system_seen && !system.append("\n\n")) || !system.append(text)) return cache_digest_refused();
    system_seen = true;
    return {};
  }
  static ShapeStatus append_item(lease::access::exclusive_access<CacheDigest> digest, ir::Json value) {
    auto encoded = sorted_cache_json(value);
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    if(!digest.write([&](auto& state) { return state.append("\n") && state.append(std::get<0>(encoded)); })) return cache_digest_refused();
    return {};
  }
  ShapeStatus step(ir::Json value) {
    if(items == std::numeric_limits<std::size_t>::max()) return invalid_shape_request("interaction lineage item count overflow");
    if(auto error = append_item(lease::access::make_rw(input), std::move(value))) return error;
    ++items;
    return {};
  }
  ShapeStatus mark(std::string message_id) {
    auto digest = input.hex();
    if(auto* error = std::get_if<Failure>(&digest)) return std::move(*error);
    tail_points.push_back({{std::move(message_id), items, std::move(std::get<0>(digest))}, {}});
    return {};
  }
  std::optional<InteractionPoint> find(std::string id) const {
    for(auto it = tail_points.rbegin(); it != tail_points.rend(); ++it)
      if(it->coordinate.message_id == id) return *it;
    for(auto it = frozen_points.rbegin(); it != frozen_points.rend(); ++it) {
      auto point = (*it)->find(id);
      if(point != (*it)->end()) return point->second;
    }
    return {};
  }
  ShapeResult<std::string> root_digest(std::string model, ir::Json tools) const {
    ir::Json system_value;
    if(system_seen) {
      auto digest = system.hex();
      if(auto* error = std::get_if<Failure>(&digest)) return std::move(*error);
      system_value = std::move(std::get<0>(digest));
    }
    auto encoded = sorted_cache_json(ir::Json::array({std::move(model), std::move(system_value), std::move(tools)}));
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    CacheDigest root;
    if(!root.initialize() || !root.append(std::get<0>(encoded))) return cache_digest_refused();
    return root.hex();
  }
  ShapeStatus freeze(lease::access::exclusive_access<WireArray> access, WireStorage& storage) {
    // Serialize each new item exactly once, retaining the byte coordinate
    // at every eligible assistant boundary in the newly sealed segment.
    return access.write([this, &storage](auto& steps) -> ShapeStatus {
      if(steps.tail.empty()) return {};
      if(steps.seam || steps.frozen_items > items || steps.tail.size() != items - steps.frozen_items)
        return invalid_shape_request("interaction lineage projection extent");
      std::string bytes;
      InteractionPoints points;
      std::size_t point = 0;
      for(std::size_t i = 0; i < steps.tail.size(); ++i) {
        if(steps.frozen_items || i) bytes.push_back(',');
        auto encoded = dump_wire(steps.tail[i]);
        if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
        bytes += std::get<0>(encoded);
        auto count = steps.frozen_items + i + 1;
        while(point < tail_points.size() && tail_points[point].coordinate.items == count) {
          auto value = std::move(tail_points[point++]);
          value.cut = std::pair{steps.frozen.size(), bytes.size()};
          auto id = value.coordinate.message_id;
          if(!points.emplace(std::move(id), std::move(value)).second) return invalid_shape_request("duplicate interaction lineage identity");
        }
      }
      if(point != tail_points.size()) return invalid_shape_request("interaction lineage coordinate missing");
      auto chunk = seal_bytes(storage, std::move(bytes));
      if(auto* error = std::get_if<Failure>(&chunk)) return std::move(*error);
      steps.frozen.push_back(std::move(std::get<0>(chunk)));
      steps.frozen_items = items;
      steps.tail = ir::Json::array();
      tail_points.clear();
      if(!points.empty()) frozen_points.push_back(std::make_shared<const InteractionPoints>(std::move(points)));
      return {};
    });
  }
};
inline ShapeResult<std::vector<http::UploadChunk>> interaction_suffix(std::vector<http::UploadChunk> chunks, std::pair<std::size_t, std::size_t> cut) {
  auto [index, offset] = cut;
  if(index >= chunks.size() || offset > chunks[index].bytes().size()) return invalid_shape_request("interaction suffix coordinate");
  while(index < chunks.size() && offset == chunks[index].bytes().size()) {
    ++index;
    offset = 0;
  }
  if(index == chunks.size()) return std::vector<http::UploadChunk>{};
  auto bytes = chunks[index].bytes();
  if(bytes[offset] != ',') return invalid_shape_request("interaction suffix separator");
  auto first = chunks[index].slice(offset + 1, bytes.size() - offset - 1);
  if(!first || first->bytes().empty()) return invalid_shape_request("interaction suffix pin");
  chunks[index] = std::move(*first);
  chunks.erase(chunks.begin(), chunks.begin() + index);
  return chunks;
}
}
