#pragma once

#include "shape_validation.hpp"
#include "wire_json.hpp"
#include <algorithm>
#include <compare>
#include <limits>
#include <set>
#include <span>

namespace pal::native_v1::model::shapes {

// The portable policy's coordinates are ordered by input item, field name,
// then block. They identify protocol blocks, never recursive user data.
enum class MarkerLane : std::uint8_t { content, output };
struct MarkerPath {
  std::size_t item;
  MarkerLane lane;
  std::size_t block;
  friend auto operator<=>(MarkerPath const&, MarkerPath const&) = default;
};
enum class MarkerMode : std::uint8_t { explicit_tail, hybrid };
struct MarkerPolicy {
  MarkerMode mode;
  bool gateway;
  std::size_t limit;
};
inline std::optional<MarkerPolicy> parse_marker_policy(ir::Json const& value) noexcept {
  if(!value.is_object() || value.size() != 3 || !value.contains("mode") || !value.contains("gateway") || !value.contains("lookup_limit") ||
     !value.at("gateway").is_boolean() || !value.at("lookup_limit").is_number_integer() || value.at("lookup_limit") < 0)
    return {};
  auto limit = value.at("lookup_limit").get<std::uint64_t>();
  if(value.at("mode") == "explicit" && (limit == 4 || limit == 52))
    return MarkerPolicy{MarkerMode::explicit_tail, value.at("gateway").get<bool>(), static_cast<std::size_t>(limit)};
  if(value.at("mode") == "hybrid" && limit == 2) return MarkerPolicy{MarkerMode::hybrid, value.at("gateway").get<bool>(), 2};
  return {};
}
inline bool marker_block(ir::Json const& value) noexcept {
  if(!value.is_object()) return false;
  auto type = value.find("type");
  return type != value.end() && (*type == "input_text" || *type == "output_text" || *type == "text" || *type == "input_image" || *type == "image_url" ||
                                 *type == "input_audio" || *type == "file" || *type == "input_file" || *type == "refusal");
}
inline std::string_view marker_lane(MarkerLane lane) noexcept { return lane == MarkerLane::content ? "content" : "output"; }

// Incremental fold of candidate facts. The retained recent inventory is
// bounded by the provider lookup limit, independent of settled history.
// The separate first/continuity/active/stable coordinates preserve the fixed
// decisions even when they have fallen out of the recent tail.
class MarkerIndex {
  MarkerPolicy policy_;
  std::optional<MarkerPath> stable_, first_, active_, continuity_;
  bool continuity_active_ = false, stopped_ = false;
  std::set<std::string, std::less<>> pending_;
  std::vector<MarkerPath> recent_;
  static void append(std::vector<MarkerPath>& out, std::optional<MarkerPath> path) {
    if(path) out.push_back(*path);
  }
  static void order(std::vector<MarkerPath>& values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
  }

public:
  explicit MarkerIndex(MarkerPolicy policy) noexcept : policy_(policy) {}
  [[nodiscard]] MarkerPolicy policy() const noexcept { return policy_; }
  [[nodiscard]] bool stopped() const noexcept { return stopped_; }
  // The compact window changes the candidate lineage. The codec separately
  // supplies whether the replaced provider prefix preserved old span facts.
  void invalidate_spans() noexcept {
    stable_.reset();
    first_.reset();
    active_.reset();
    continuity_.reset();
    continuity_active_ = false;
    recent_.clear();
  }
  void window(bool preserves_spans) noexcept {
    if(!preserves_spans) invalidate_spans();
    if(stopped_) return;
    first_.reset();
    active_.reset();
    continuity_.reset();
    continuity_active_ = false;
    recent_.clear();
  }
  void observe(ir::MessageView message, std::optional<MarkerPath> last, std::optional<MarkerPath> continuity = {}) {
    if(stopped_) return;
    if(message.state != ir::State::complete || message.prompt_region == ir::Region::active_dynamic) {
      stopped_ = true;
      return;
    }
    for(auto const& part : message.parts) {
      if(auto* call = std::get_if<ir::ToolCall>(&part)) pending_.insert(call->call_id);
      else if(auto* result = std::get_if<ir::ToolResult>(&part)) pending_.erase(result->call_id);
    }
    if(!pending_.empty() || message.prompt_region == ir::Region::unspecified) return;
    if(continuity) {
      continuity_ = continuity;
      continuity_active_ = message.prompt_region == ir::Region::active_input;
    }
    if(!last) return;
    if(message.prompt_region == ir::Region::stable_system) {
      stable_ = last;
      return;
    }
    if(!first_ || *last < *first_) first_ = last;
    if(message.prompt_region == ir::Region::active_input) active_ = last;
    if(policy_.mode == MarkerMode::explicit_tail) {
      auto position = std::lower_bound(recent_.begin(), recent_.end(), *last);
      if(position == recent_.end() || *position != *last) recent_.insert(position, *last);
      if(recent_.size() > policy_.limit) recent_.erase(recent_.begin());
    }
  }
  [[nodiscard]] std::vector<MarkerPath> possible_paths() const {
    std::vector<MarkerPath> values;
    values.reserve(recent_.size() + 4);
    values.insert(values.end(), recent_.begin(), recent_.end());
    append(values, stable_);
    append(values, first_);
    append(values, active_);
    append(values, continuity_);
    order(values);
    return values;
  }
  [[nodiscard]] std::vector<MarkerPath> select() const {
    std::vector<MarkerPath> selected;
    selected.reserve(policy_.limit);
    append(selected, stable_);
    auto anchor = policy_.mode == MarkerMode::explicit_tail ? (continuity_ ? continuity_ : first_) : (continuity_active_ || !active_ ? continuity_ : active_);
    append(selected, anchor);
    order(selected);
    auto fixed = selected.size();
    if(policy_.mode == MarkerMode::explicit_tail)
      for(auto it = recent_.rbegin(); it != recent_.rend() && selected.size() < policy_.limit; ++it)
        if(!std::binary_search(selected.begin(), selected.begin() + fixed, *it)) selected.push_back(*it);
    order(selected);
    return selected;
  }
};

struct MarkerOffset {
  MarkerPath path;
  std::size_t offset;
};
// Serialize a freshly projected item exactly as ordered JSON. Candidate
// offsets point immediately before the selected block's closing brace in
// the same output buffer; when no candidate exists use the ordinary codec.
// No byte search can mistake an escaped brace or user payload for a slot.
inline ShapeStatus append_marker_item(ir::Json const& item, std::span<MarkerPath const> candidates, std::string& bytes, std::vector<MarkerOffset>& offsets) {
  if(candidates.empty()) {
    auto encoded = dump_wire(item);
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    bytes += std::get<0>(encoded);
    return {};
  }
  if(!item.is_object()) return invalid_shape_request("marker item is not an object");
  if(auto error = validate_wire_json(item)) return request_ir_failure(*error);
  auto before = offsets.size();
  bytes += '{';
  bool first = true;
  for(auto it = item.begin(); it != item.end(); ++it) {
    if(!first) bytes += ',';
    first = false;
    bytes += ir::Json(it.key()).dump();
    bytes += ':';
    auto target = std::find_if(candidates.begin(), candidates.end(), [&](auto const& path) { return marker_lane(path.lane) == it.key(); });
    if(target == candidates.end()) {
      bytes += it->dump();
      continue;
    }
    if(!it->is_array()) return invalid_shape_request("marker block lane is not an array");
    bytes += '[';
    for(std::size_t i = 0; i < it->size(); ++i) {
      if(i) bytes += ',';
      auto const& block = (*it)[i];
      bytes += block.dump();
      for(auto const& path : candidates)
        if(marker_lane(path.lane) == it.key() && path.block == i) {
          if(!marker_block(block) || bytes.back() != '}') return invalid_shape_request("invalid cache marker target");
          offsets.push_back({path, bytes.size() - 1});
        }
    }
    bytes += ']';
  }
  bytes += '}';
  if(offsets.size() - before != candidates.size()) return invalid_shape_request("cache marker coordinate missing");
  return {};
}

struct FrozenMarkerSite {
  MarkerPath path;
  std::size_t chunk_index, offset;
  http::UploadChunk source;
};
class MarkerProjection {
  MarkerIndex index_;
  std::vector<FrozenMarkerSite> sites_;
  http::UploadChunk fragment_;
  void prune(std::span<MarkerPath const> possible) {
    std::erase_if(sites_, [&](auto const& site) { return !std::binary_search(possible.begin(), possible.end(), site.path); });
  }
  static ir::Json* target(ir::Json& items, std::size_t frozen, MarkerPath path) {
    if(path.item < frozen || path.item - frozen >= items.size() || !items.is_array()) return nullptr;
    auto& item = items[path.item - frozen];
    if(!item.is_object()) return nullptr;
    auto lane = item.find(marker_lane(path.lane));
    if(lane == item.end() || !lane->is_array() || path.block >= lane->size() || !marker_block((*lane)[path.block])) return nullptr;
    return std::addressof((*lane)[path.block]);
  }

public:
  explicit MarkerProjection(MarkerPolicy policy) noexcept : index_(policy) {}
  [[nodiscard]] MarkerIndex& index() noexcept { return index_; }
  [[nodiscard]] MarkerIndex const& index() const noexcept { return index_; }
  void discard_from(std::size_t first) {
    std::erase_if(sites_, [&](auto const& site) { return site.path.item >= first; });
  }
  // Record source coordinates while sealing the newly frozen items. Existing
  // chunks and their exact pins are never re-read or re-serialized.
  ShapeStatus freeze(std::vector<http::UploadChunk>& chunks, std::size_t& frozen, ir::Json const& values, std::size_t start, std::size_t count,
                     WireStorage& storage) {
    auto possible = index_.possible_paths();
    prune(possible);
    if(!count) return {};
    if(!values.is_array() || start > values.size() || count > values.size() - start || count > std::numeric_limits<std::size_t>::max() - frozen)
      return invalid_shape_request("marker frozen item extent");
    std::string bytes;
    std::vector<MarkerOffset> offsets;
    offsets.reserve(possible.size());
    for(std::size_t i = 0; i < count; ++i) {
      if(frozen || i) bytes += ',';
      auto item = frozen + i;
      auto first = std::lower_bound(possible.begin(), possible.end(), item, [](auto const& path, auto value) { return path.item < value; });
      auto last = std::upper_bound(first, possible.end(), item, [](auto value, auto const& path) { return value < path.item; });
      if(auto error = append_marker_item(values[start + i], std::span(first, last), bytes, offsets)) return error;
    }
    auto sealed = storage.seal(std::move(bytes));
    if(!sealed) return failure(FailureKind::unavailable, Extent::not_submitted, "marker projection storage refused");
    if(!offsets.empty() && !fragment_) {
      fragment_ = storage.seal(",\"prompt_cache_breakpoint\":{\"mode\":\"explicit\"}");
      if(!fragment_) return failure(FailureKind::unavailable, Extent::not_submitted, "marker wire fragment storage refused");
    }
    for(auto const& site : offsets) sites_.push_back({site.path, chunks.size(), site.offset, sealed});
    chunks.push_back(std::move(sealed));
    frozen += count;
    return {};
  }
  // Apply only to a request-local projection. The stable cached state keeps
  // the canonical unmarked backing pins and the bounded candidate index.
  ShapeStatus apply(ir::Json& tail, std::vector<http::UploadChunk>& chunks, std::size_t frozen) const {
    auto selected = index_.select();
    std::vector<MarkerPath> targets;
    std::vector<FrozenMarkerSite const*> sites;
    targets.reserve(selected.size());
    sites.reserve(selected.size());
    for(auto path : selected) {
      if(path.item >= frozen) {
        auto* block = target(tail, frozen, path);
        if(!block) return invalid_shape_request("cache marker tail target missing");
        targets.push_back(path);
        continue;
      }
      auto site = std::find_if(sites_.begin(), sites_.end(), [&](auto const& value) { return value.path == path; });
      if(site == sites_.end()) return invalid_shape_request("cache marker frozen target missing");
      sites.push_back(std::addressof(*site));
    }
    if(!sites.empty()) {
      if(!fragment_) return invalid_shape_request("cache marker fragment missing");
      std::sort(sites.begin(), sites.end(), [](auto* a, auto* b) { return std::pair{a->chunk_index, a->offset} < std::pair{b->chunk_index, b->offset}; });
      std::vector<http::UploadInsertion> patches;
      patches.reserve(sites.size());
      for(auto* site : sites) patches.push_back({site->chunk_index, site->offset, site->source, fragment_});
      auto patched = http::insert_upload_chunks(http::ChunkBody{std::move(chunks)}, patches);
      if(!std::holds_alternative<http::ChunkBody>(patched)) return invalid_shape_request("cache marker frozen coordinate changed");
      chunks = std::move(std::get<http::ChunkBody>(patched).chunks);
    }
    for(auto path : targets) (*target(tail, frozen, path))["prompt_cache_breakpoint"] = {{"mode", "explicit"}};
    return {};
  }
};

}
