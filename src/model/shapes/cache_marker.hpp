#pragma once

#include "shape_validation.hpp"
#include "marker_digest.hpp"
#include "wire_json.hpp"
#include <algorithm>
#include <compare>
#include <limits>
#include <set>
#include <span>

namespace pal::native_v1::model::shapes {

// The portable policy's coordinates are ordered by input item, field name,
// then block. They identify protocol blocks, never recursive user data.
using MarkerLane = CacheMarkerLane;
using MarkerMode = CacheMarkerMode;
struct MarkerPolicy {
    MarkerMode mode;
    bool gateway;
    std::size_t limit;
};
inline std::optional<MarkerPolicy> parse_marker_policy(ir::Json const& value) noexcept {
    if (!value.is_object() || value.size() != 3 || !value.contains("mode") ||
        !value.contains("gateway") || !value.contains("lookup_limit") ||
        !value.at("gateway").is_boolean() || !value.at("lookup_limit").is_number_integer() ||
        value.at("lookup_limit") < 0)
        return {};
    auto limit = value.at("lookup_limit").get<std::uint64_t>();
    if (value.at("mode") == "explicit" && (limit == 4 || limit == 52))
        return MarkerPolicy{MarkerMode::explicit_tail, value.at("gateway").get<bool>(),
                            static_cast<std::size_t>(limit)};
    if (value.at("mode") == "hybrid" && limit == 2)
        return MarkerPolicy{MarkerMode::hybrid, value.at("gateway").get<bool>(), 2};
    return {};
}
inline bool marker_block(ir::Json const& value) noexcept {
    if (!value.is_object())
        return false;
    auto type = value.find("type");
    return type != value.end() &&
           (*type == "input_text" || *type == "output_text" || *type == "text" ||
            *type == "input_image" || *type == "image_url" || *type == "input_audio" ||
            *type == "file" || *type == "input_file" || *type == "refusal");
}
inline std::string_view marker_lane(MarkerLane lane) noexcept {
    return lane == MarkerLane::content ? "content" : "output";
}

// Incremental fold of candidate facts. The retained recent inventory is
// bounded by the provider lookup limit, independent of settled history.
// The separate first/continuity/active/stable coordinates preserve the fixed
// decisions even when they have fallen out of the recent tail.
struct MarkerOwner {
    MarkerPath path;
    std::string message_id;
    std::uint64_t position;
    bool closed_anchor;
    bool continuity_only;
};
class MarkerIndex {
    MarkerPolicy policy_;
    StrategyAccess strategy_;
    std::optional<MarkerPath> stable_, first_, active_, continuity_, frontier_;
    bool continuity_active_ = false, stopped_ = false;
    std::set<std::string, std::less<>> pending_;
    std::vector<MarkerPath> recent_;
    std::vector<MarkerOwner> owners_;
    std::uint64_t position_ = 0;
    bool retained(MarkerPath path) const noexcept {
        return stable_ == path || first_ == path || active_ == path || continuity_ == path ||
               frontier_ == path || std::binary_search(recent_.begin(), recent_.end(), path);
    }
    void prune_owners() {
        std::erase_if(owners_, [&](auto const& owner) { return !retained(owner.path); });
    }
    void remember(MarkerPath path, ir::MessageView message, std::uint64_t position,
                  bool continuity_only) {
        auto found = std::find_if(owners_.begin(), owners_.end(),
                                  [&](auto const& owner) { return owner.path == path; });
        MarkerOwner owner{path, std::string(message.message_id), position,
                          message.role != ir::Role::system && message.role != ir::Role::developer,
                          continuity_only};
        if (found == owners_.end())
            owners_.push_back(std::move(owner));
        else
            *found = std::move(owner);
    }
    static void append(std::vector<MarkerPath>& out, std::optional<MarkerPath> path) {
        if (path)
            out.push_back(*path);
    }
    static void order(std::vector<MarkerPath>& values) {
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
    }

  public:
    MarkerIndex(MarkerPolicy policy, StrategyAccess strategy) noexcept
        : policy_(policy), strategy_(std::move(strategy)) {}
    [[nodiscard]] MarkerPolicy policy() const noexcept {
        return policy_;
    }
    [[nodiscard]] bool stopped() const noexcept {
        return stopped_;
    }
    // The compact window changes the candidate lineage. The codec separately
    // supplies whether the replaced provider prefix preserved old span facts.
    void invalidate_spans() noexcept {
        stable_.reset();
        first_.reset();
        active_.reset();
        continuity_.reset();
        frontier_.reset();
        continuity_active_ = false;
        recent_.clear();
        owners_.clear();
    }
    void window(bool preserves_spans) noexcept {
        if (!preserves_spans)
            invalidate_spans();
        if (stopped_)
            return;
        first_.reset();
        active_.reset();
        continuity_.reset();
        frontier_.reset();
        continuity_active_ = false;
        recent_.clear();
        prune_owners();
    }
    void observe(ir::MessageView message, std::optional<MarkerPath> last,
                 std::optional<MarkerPath> continuity = {},
                 std::optional<ir::Region> region_override = {}) {
        auto region = region_override.value_or(message.prompt_region);
        auto position = position_++;
        if (stopped_)
            return;
        if (message.state != ir::State::complete || region == ir::Region::active_dynamic) {
            stopped_ = true;
            return;
        }
        for (auto const& part : message.parts) {
            if (auto* call = std::get_if<ir::ToolCall>(&part))
                pending_.insert(call->call_id);
            else if (auto* result = std::get_if<ir::ToolResult>(&part))
                pending_.erase(result->call_id);
        }
        if (!pending_.empty() || region == ir::Region::unspecified)
            return;
        if (continuity) {
            continuity_ = continuity;
            continuity_active_ = region == ir::Region::active_input;
            remember(*continuity, message, position, true);
        }
        if (!last) {
            prune_owners();
            return;
        }
        remember(*last, message, position, false);
        if (region == ir::Region::stable_system) {
            stable_ = last;
            prune_owners();
            return;
        }
        if (!first_ || *last < *first_)
            first_ = last;
        if (region == ir::Region::active_input)
            active_ = last;
        if (region == ir::Region::active_history && policy_.mode == MarkerMode::hybrid)
            frontier_ = last;
        if (policy_.mode == MarkerMode::explicit_tail) {
            auto position = std::lower_bound(recent_.begin(), recent_.end(), *last);
            if (position == recent_.end() || *position != *last)
                recent_.insert(position, *last);
            if (recent_.size() > policy_.limit)
                recent_.erase(recent_.begin());
        }
        prune_owners();
    }
    [[nodiscard]] std::optional<MarkerPath> frontier() const noexcept {
        return frontier_;
    }
    [[nodiscard]] MarkerOwner const* owner(MarkerPath path) const noexcept {
        auto found = std::find_if(owners_.begin(), owners_.end(),
                                  [&](auto const& value) { return value.path == path; });
        return found == owners_.end() ? nullptr : std::addressof(*found);
    }
    [[nodiscard]] CacheMarkerLabel label(MarkerPath path, MarkerPath last,
                                         std::optional<MarkerPath> anchor) const noexcept {
        if (stable_ == path)
            return CacheMarkerLabel::stable;
        if (anchor == path)
            return CacheMarkerLabel::anchor_fixed;
        return path == last ? CacheMarkerLabel::tail_current : CacheMarkerLabel::tail_previous;
    }
    [[nodiscard]] std::vector<MarkerPath> possible_paths() const {
        std::vector<MarkerPath> values;
        values.reserve(recent_.size() + 5);
        values.insert(values.end(), recent_.begin(), recent_.end());
        append(values, stable_);
        append(values, first_);
        append(values, active_);
        append(values, continuity_);
        append(values, frontier_);
        order(values);
        return values;
    }
    [[nodiscard]] MarkerSelection select() const {
        return strategy_->select_markers({policy_.mode, policy_.limit, stable_, first_, active_,
                                          continuity_, continuity_active_, recent_});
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
inline ShapeStatus append_marker_item(ir::Json const& item, std::span<MarkerPath const> candidates,
                                      std::string& bytes, std::vector<MarkerOffset>& offsets) {
    if (candidates.empty()) {
        auto encoded = dump_wire(item);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        bytes += std::get<0>(encoded);
        return {};
    }
    if (!item.is_object())
        return invalid_shape_request("marker item is not an object");
    if (auto error = validate_wire_json(item))
        return request_ir_failure(*error);
    auto before = offsets.size();
    bytes += '{';
    bool first = true;
    for (auto it = item.begin(); it != item.end(); ++it) {
        if (!first)
            bytes += ',';
        first = false;
        bytes += ir::Json(it.key()).dump();
        bytes += ':';
        auto target = std::find_if(candidates.begin(), candidates.end(), [&](auto const& path) {
            return marker_lane(path.lane) == it.key();
        });
        if (target == candidates.end()) {
            bytes += it->dump();
            continue;
        }
        if (!it->is_array())
            return invalid_shape_request("marker block lane is not an array");
        bytes += '[';
        for (std::size_t i = 0; i < it->size(); ++i) {
            if (i)
                bytes += ',';
            auto const& block = (*it)[i];
            bytes += block.dump();
            for (auto const& path : candidates)
                if (marker_lane(path.lane) == it.key() && path.block == i) {
                    if (!marker_block(block) || bytes.back() != '}')
                        return invalid_shape_request("invalid cache marker target");
                    offsets.push_back({path, bytes.size() - 1});
                }
        }
        bytes += ']';
    }
    bytes += '}';
    if (offsets.size() - before != candidates.size())
        return invalid_shape_request("cache marker coordinate missing");
    return {};
}

struct MarkerDigestPoint {
    MarkerPath path;
    CacheDigest digest;
    std::string parent_type;
};
inline std::string marker_parent_type(ir::Json const& item) {
    for (auto key : {"type", "role"})
        if (auto found = item.find(key); found != item.end() && found->is_string())
            return found->get<std::string>();
    return "unknown";
}
inline ShapeStatus digest_marker_item(ir::Json const& item, std::span<MarkerPath const> paths,
                                      bool preceding, CacheDigest& rolling,
                                      std::vector<MarkerDigestPoint>& snapshots) {
    if (preceding && !rolling.append(","))
        return cache_digest_refused();
    auto canonical = sorted_cache_json(item);
    if (auto* error = std::get_if<Failure>(&canonical))
        return std::move(*error);
    auto const& full = std::get<0>(canonical);
    for (auto path : paths) {
        auto lane = item.find(marker_lane(path.lane));
        if (lane == item.end() || !lane->is_array() || path.block >= lane->size())
            return invalid_shape_request("cache digest coordinate missing");
        auto snapshot = rolling;
        if (path.block + 1 == lane->size()) {
            if (!snapshot.append(full))
                return cache_digest_refused();
        } else {
            // An interior marker retains the item's other fields and only cuts
            // the selected array, exactly as the portable provider-prefix rule.
            auto truncated = item;
            auto& blocks = truncated[marker_lane(path.lane)];
            blocks.erase(blocks.begin() + static_cast<ir::Json::difference_type>(path.block + 1),
                         blocks.end());
            auto bytes = sorted_cache_json(truncated);
            if (auto* error = std::get_if<Failure>(&bytes))
                return std::move(*error);
            if (!snapshot.append(std::get<0>(bytes)))
                return cache_digest_refused();
        }
        snapshots.push_back({path, snapshot, marker_parent_type(item)});
    }
    if (!rolling.append(full))
        return cache_digest_refused();
    return {};
}
struct FrozenMarkerSite {
    MarkerPath path;
    std::size_t chunk_index, offset;
    http::UploadChunk source;
    CacheDigest digest;
    std::string parent_type;
};
class MarkerProjection {
    MarkerIndex index_;
    std::vector<FrozenMarkerSite> sites_;
    http::UploadChunk fragment_;
    CacheDigest frozen_digest_;
    std::size_t digest_items_ = 0;
    bool track_digest_ = true;
    bool include_ = false, begun_ = false;
    struct DigestCheckpoint {
        std::size_t items;
        CacheDigest state;
    };
    std::vector<DigestCheckpoint> rollback_;
    void prune(std::span<MarkerPath const> possible) {
        std::erase_if(sites_, [&](auto const& site) {
            return !std::binary_search(possible.begin(), possible.end(), site.path);
        });
    }
    static ir::Json* target(ir::Json& items, std::size_t frozen, MarkerPath path) {
        if (path.item < frozen || path.item - frozen >= items.size() || !items.is_array())
            return nullptr;
        auto& item = items[path.item - frozen];
        if (!item.is_object())
            return nullptr;
        auto lane = item.find(marker_lane(path.lane));
        if (lane == item.end() || !lane->is_array() || path.block >= lane->size() ||
            !marker_block((*lane)[path.block]))
            return nullptr;
        return std::addressof((*lane)[path.block]);
    }

  public:
    MarkerProjection(MarkerPolicy policy, StrategyAccess strategy) noexcept
        : index_(policy, std::move(strategy)) {}
    [[nodiscard]] MarkerIndex& index() noexcept {
        return index_;
    }
    [[nodiscard]] MarkerIndex const& index() const noexcept {
        return index_;
    }
    ShapeStatus begin(bool include, bool track_digest = true) noexcept {
        include_ = include;
        track_digest_ = track_digest;
        if (!track_digest_) {
            begun_ = true;
            return {};
        }
        begun_ = frozen_digest_.initialize() &&
                 frozen_digest_.append(
                     include ? "{\"include\":[\"reasoning.encrypted_content\"],\"input\":["
                             : "{\"input\":[");
        return begun_ ? ShapeStatus{} : ShapeStatus(cache_digest_refused());
    }
    ShapeStatus discard_from(std::size_t first, std::size_t frozen) {
        std::erase_if(sites_, [&](auto const& site) { return site.path.item >= first; });
        if (frozen == digest_items_)
            return {};
        if (!track_digest_) {
            if (frozen > digest_items_)
                return invalid_shape_request("cache marker rollback extent");
            digest_items_ = frozen;
            return {};
        }
        auto found = std::find_if(rollback_.begin(), rollback_.end(),
                                  [&](auto const& point) { return point.items == frozen; });
        if (frozen > digest_items_ || found == rollback_.end())
            return invalid_shape_request("cache digest rollback coordinate missing");
        frozen_digest_ = found->state;
        digest_items_ = frozen;
        rollback_.erase(found, rollback_.end());
        return {};
    }
    // Readdress the exact old sources before replacing their local inventory.
    // This changes only byte coordinates; marker paths and digests stay intact.
    ShapeStatus pack_prefix(std::span<http::UploadChunk const> old, std::size_t begin,
                            std::size_t end, std::span<http::UploadChunk const> packed) {
        if (begin > end || end > old.size() || packed.empty())
            return invalid_shape_request("cache marker packed extent changed");
        // One linear prefix sum over the changed run; already sealed blocks
        // never participate. Rebind each marker to its exact new source pin.
        std::vector<std::size_t> starts{0};
        for (auto const& chunk : old.subspan(begin, end - begin))
            starts.push_back(starts.back() + chunk.bytes().size());
        std::vector<std::size_t> ends;
        std::size_t total = 0;
        for (auto const& chunk : packed) {
            total += chunk.bytes().size();
            ends.push_back(total);
        }
        if (total != starts.back())
            return invalid_shape_request("cache marker packed extent changed");
        for (auto const& site : sites_)
            if (site.chunk_index >= old.size() || site.source != old[site.chunk_index] ||
                site.offset > site.source.bytes().size())
                return invalid_shape_request("cache marker packed coordinate changed");
        for (auto& site : sites_) {
            if (site.chunk_index < begin)
                continue;
            if (site.chunk_index >= end) {
                site.chunk_index = begin + packed.size() + (site.chunk_index - end);
                continue;
            }
            const auto logical = starts[site.chunk_index - begin] + site.offset;
            auto it = std::lower_bound(ends.begin(), ends.end(), logical);
            if (it == ends.end())
                return invalid_shape_request("cache marker packed offset changed");
            const auto block = static_cast<std::size_t>(it - ends.begin());
            site.chunk_index = begin + block;
            site.offset = logical - (block ? ends[block - 1] : 0);
            site.source = packed[block];
        }
        return {};
    }
    // Record source coordinates while sealing the newly frozen items. Existing
    // chunks and their exact pins are never re-read or re-serialized.
    ShapeStatus freeze(std::vector<http::UploadChunk>& chunks, std::size_t& frozen,
                       ir::Json const& values, std::size_t start, std::size_t count,
                       WireStorage& storage, bool removable = false) {
        auto possible = index_.possible_paths();
        prune(possible);
        if (!count)
            return {};
        if (!begun_ || digest_items_ != frozen)
            return invalid_shape_request("cache digest frozen extent changed");
        if (!values.is_array() || start > values.size() || count > values.size() - start ||
            count > std::numeric_limits<std::size_t>::max() - frozen)
            return invalid_shape_request("marker frozen item extent");
        std::string bytes;
        std::vector<MarkerOffset> offsets;
        std::vector<MarkerDigestPoint> digests;
        offsets.reserve(possible.size());
        digests.reserve(possible.size());
        auto digest = frozen_digest_;
        if (!removable)
            rollback_.clear();
        for (std::size_t i = 0; i < count; ++i) {
            if (frozen || i)
                bytes += ',';
            auto item = frozen + i;
            if (removable && track_digest_)
                rollback_.push_back({item, digest});
            auto first =
                std::lower_bound(possible.begin(), possible.end(), item,
                                 [](auto const& path, auto value) { return path.item < value; });
            auto last =
                std::upper_bound(first, possible.end(), item,
                                 [](auto value, auto const& path) { return value < path.item; });
            if (auto error =
                    append_marker_item(values[start + i], std::span(first, last), bytes, offsets))
                return error;
            if (track_digest_)
                if (auto error = digest_marker_item(values[start + i], std::span(first, last),
                                                    item != 0, digest, digests))
                    return error;
        }
        auto sealed = storage.seal(std::move(bytes));
        if (!sealed)
            return failure(FailureKind::unavailable, Extent::not_submitted,
                           "marker projection storage refused");
        if (!offsets.empty() && !fragment_) {
            fragment_ = storage.seal(",\"prompt_cache_breakpoint\":{\"mode\":\"explicit\"}");
            if (!fragment_)
                return failure(FailureKind::unavailable, Extent::not_submitted,
                               "marker wire fragment storage refused");
        }
        for (auto const& site : offsets) {
            if (track_digest_) {
                auto proof = std::find_if(digests.begin(), digests.end(), [&](auto const& point) {
                    return point.path == site.path;
                });
                if (proof == digests.end())
                    return invalid_shape_request("cache digest slot missing");
                sites_.push_back({site.path, chunks.size(), site.offset, sealed, proof->digest,
                                  proof->parent_type});
            } else
                sites_.push_back({site.path, chunks.size(), site.offset, sealed, {}, {}});
        }
        chunks.push_back(std::move(sealed));
        frozen += count;
        frozen_digest_ = digest;
        digest_items_ = frozen;
        return {};
    }
    ShapeResult<CacheMarkerEvidence> describe(ir::Json const& body, std::size_t frozen,
                                              bool instructions_suffix, bool placeholder) const {
        if (!track_digest_ || !begun_ || digest_items_ != frozen || !body.contains("input") ||
            !body.at("input").is_array() || !body.contains("prompt_cache_key") ||
            !body.at("prompt_cache_key").is_string() || body.contains("include") != include_)
            return invalid_shape_request("cache boundary root changed");
        if (include_ && body.at("include") != ir::Json::array({"reasoning.encrypted_content"}))
            return invalid_shape_request("cache boundary include changed");
        ir::Json suffix_fields = ir::Json::object();
        for (auto it = body.begin(); it != body.end(); ++it) {
            auto const& key = it.key();
            if (key == "input" || key == "include" || key == "max_output_tokens" ||
                key == "temperature" || key == "prompt_cache_key" || key == "session_id" ||
                key == "prompt_cache_options" || (instructions_suffix && key == "instructions"))
                continue;
            if (key < "input")
                return invalid_shape_request("cache boundary unexpected leading field");
            suffix_fields[key] = *it;
        }
        auto encoded_suffix = sorted_cache_json(suffix_fields);
        if (auto* error = std::get_if<Failure>(&encoded_suffix))
            return std::move(*error);
        auto const& encoded = std::get<0>(encoded_suffix);
        std::string suffix = "]";
        if (encoded.size() > 2) {
            suffix += ',';
            suffix.append(encoded, 1, encoded.size() - 2);
        }
        suffix += '}';
        auto selection = index_.select();
        auto selected = std::move(selection.paths);
        auto needed = selected;
        if (auto frontier = index_.frontier();
            frontier && !std::binary_search(needed.begin(), needed.end(), *frontier)) {
            needed.push_back(*frontier);
            std::sort(needed.begin(), needed.end());
        }
        auto rolling = frozen_digest_;
        std::vector<MarkerDigestPoint> tail_points;
        auto const& tail = body.at("input");
        for (std::size_t i = 0; i < tail.size(); ++i) {
            auto item = frozen + i;
            auto first =
                std::lower_bound(needed.begin(), needed.end(), item,
                                 [](auto const& path, auto value) { return path.item < value; });
            auto last =
                std::upper_bound(first, needed.end(), item,
                                 [](auto value, auto const& path) { return value < path.item; });
            if (auto error = digest_marker_item(tail[i], std::span(first, last), item != 0, rolling,
                                                tail_points))
                return std::move(*error);
        }
        if (!rolling.append(suffix))
            return cache_digest_refused();
        auto policy = index_.policy();
        CacheMarkerEvidence result{policy.mode,
                                   policy.gateway,
                                   policy.limit,
                                   body.at("prompt_cache_key").get<std::string>(),
                                   0,
                                   placeholder ? 0 : rolling.token_estimate(),
                                   instructions_suffix,
                                   {}};
        result.points.reserve(selected.size());
        for (auto path : needed) {
            std::optional<CacheDigest> digest;
            std::string parent_type;
            if (path.item < frozen) {
                auto found = std::find_if(sites_.begin(), sites_.end(),
                                          [&](auto const& point) { return point.path == path; });
                if (found != sites_.end()) {
                    digest = found->digest;
                    parent_type = found->parent_type;
                }
            } else {
                auto found = std::find_if(tail_points.begin(), tail_points.end(),
                                          [&](auto const& point) { return point.path == path; });
                if (found != tail_points.end()) {
                    digest = found->digest;
                    parent_type = found->parent_type;
                }
            }
            if (!digest || !digest->append(suffix))
                return invalid_shape_request("cache boundary digest missing");
            auto estimate = digest->token_estimate();
            result.estimated_prefix_tokens = std::max(result.estimated_prefix_tokens, estimate);
            if (!std::binary_search(selected.begin(), selected.end(), path))
                continue;
            auto owner = index_.owner(path);
            if (!owner)
                return invalid_shape_request("cache boundary owner missing");
            auto fingerprint = digest->hex();
            if (auto* error = std::get_if<Failure>(&fingerprint))
                return std::move(*error);
            result.points.push_back({index_.label(path, selected.back(), selection.anchor),
                                     path.lane, path.item, path.block, owner->position,
                                     owner->closed_anchor, owner->message_id,
                                     std::move(std::get<0>(fingerprint)), estimate,
                                     std::move(parent_type), owner->continuity_only});
        }
        return result;
    }
    // Apply only to a request-local projection. The stable cached state keeps
    // the canonical unmarked backing pins and the bounded candidate index.
    ShapeStatus apply(ir::Json& tail, std::vector<http::UploadChunk>& chunks,
                      std::size_t frozen) const {
        auto selection = index_.select();
        auto selected = std::move(selection.paths);
        std::vector<MarkerPath> targets;
        std::vector<FrozenMarkerSite const*> sites;
        targets.reserve(selected.size());
        sites.reserve(selected.size());
        for (auto path : selected) {
            if (path.item >= frozen) {
                auto* block = target(tail, frozen, path);
                if (!block)
                    return invalid_shape_request("cache marker tail target missing");
                targets.push_back(path);
                continue;
            }
            auto site = std::find_if(sites_.begin(), sites_.end(),
                                     [&](auto const& value) { return value.path == path; });
            if (site == sites_.end())
                return invalid_shape_request("cache marker frozen target missing");
            sites.push_back(std::addressof(*site));
        }
        if (!sites.empty()) {
            if (!fragment_)
                return invalid_shape_request("cache marker fragment missing");
            std::sort(sites.begin(), sites.end(), [](auto* a, auto* b) {
                return std::pair{a->chunk_index, a->offset} < std::pair{b->chunk_index, b->offset};
            });
            std::vector<http::UploadInsertion> patches;
            patches.reserve(sites.size());
            for (auto* site : sites)
                patches.push_back({site->chunk_index, site->offset, site->source, fragment_});
            auto patched = http::insert_upload_chunks(http::ChunkBody{std::move(chunks)}, patches);
            if (!std::holds_alternative<http::ChunkBody>(patched))
                return invalid_shape_request("cache marker frozen coordinate changed");
            chunks = std::move(std::get<http::ChunkBody>(patched).chunks);
        }
        for (auto path : targets)
            (*target(tail, frozen, path))["prompt_cache_breakpoint"] = {{"mode", "explicit"}};
        return {};
    }
};

}
