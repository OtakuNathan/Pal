#pragma once
#include "pal_native/drain.hpp"

#include "../../include/pal_native/drain.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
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
inline std::optional<MarkerPolicy> parse_marker_policy(ir::Json const* value) noexcept {
    if (!value->is_object() || value->size() != 3 || !value->contains("mode") ||
        !value->contains("gateway") || !value->contains("lookup_limit") ||
        !value->at("gateway").is_boolean() || !value->at("lookup_limit").is_number_integer() ||
        value->at("lookup_limit") < 0)
        return {};
    auto limit = value->at("lookup_limit").get<std::uint64_t>();
    if (value->at("mode") == "explicit" && (limit == 4 || limit == 52))
        return MarkerPolicy{MarkerMode::explicit_tail, value->at("gateway").get<bool>(),
                            static_cast<std::size_t>(limit)};
    if (value->at("mode") == "hybrid" && limit == 2)
        return MarkerPolicy{MarkerMode::hybrid, value->at("gateway").get<bool>(), 2};
    return {};
}
inline bool marker_block(ir::Json const* value) noexcept {
    if (!value->is_object())
        return false;
    auto type = value->find("type");
    return type != value->end() &&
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
        auto obsolete = std::ranges::remove_if(
            owners_, [this](MarkerPath p) { return !retained(p); }, &MarkerOwner::path);
        owners_.erase(obsolete.begin(), obsolete.end());
    }
    void remember(MarkerPath path, ir::MessageView message, std::uint64_t position,
                  bool continuity_only) {
        auto found = std::ranges::find(owners_, path, &MarkerOwner::path);
        auto closed = message.role != ir::Role::system && message.role != ir::Role::developer;
        if (found == owners_.end())
            owners_.push_back(
                {path, std::string(message.message_id), position, closed, continuity_only});
        else {
            found->message_id.assign(message.message_id);
            found->position = position;
            found->closed_anchor = closed;
            found->continuity_only = continuity_only;
        }
    }
    static void append(std::vector<MarkerPath>* out, std::optional<MarkerPath> path) {
        if (path)
            out->push_back(*path);
    }
    static void order(std::vector<MarkerPath>* values) {
        std::sort(values->begin(), values->end());
        values->erase(std::unique(values->begin(), values->end()), values->end());
    }

  public:
    MarkerIndex(MarkerPolicy policy, StrategyAccess strategy) noexcept
        : policy_(policy), strategy_(transfer::move(strategy)) {}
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
                 std::optional<MarkerPath> continuity, std::optional<ir::Region> region_override) {
        auto region = region_override.value_or(message.prompt_region);
        auto position = position_++;
        if (stopped_)
            return;
        if (message.state != ir::State::complete || region == ir::Region::active_dynamic) {
            stopped_ = true;
            return;
        }
        for (auto part = message.parts.begin(); part != message.parts.end(); ++part) {
            if (auto* call = std::get_if<ir::ToolCall>(&*part))
                pending_.insert(call->call_id);
            else if (auto* result = std::get_if<ir::ToolResult>(&*part))
                pending_.erase(result->call_id);
        }
        if (!pending_.empty() || region == ir::Region::unspecified)
            return;
        if (continuity) {
            continuity_.emplace(*continuity);
            continuity_active_ = region == ir::Region::active_input;
            remember(*continuity, message, position, true);
        }
        if (!last) {
            prune_owners();
            return;
        }
        remember(*last, message, position, false);
        if (region == ir::Region::stable_system) {
            stable_.emplace(*last);
            prune_owners();
            return;
        }
        if (!first_ || *last < *first_)
            first_.emplace(*last);
        if (region == ir::Region::active_input)
            active_.emplace(*last);
        if (region == ir::Region::active_history && policy_.mode == MarkerMode::hybrid)
            frontier_.emplace(*last);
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
        auto found = std::ranges::find(owners_, path, &MarkerOwner::path);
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
        append(&values, stable_);
        append(&values, first_);
        append(&values, active_);
        append(&values, continuity_);
        append(&values, frontier_);
        order(&values);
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
inline ShapeStatus append_marker_item(ir::Json const* item, std::span<MarkerPath const> candidates,
                                      std::string* bytes, std::vector<MarkerOffset>* offsets) {
    if (candidates.empty()) {
        auto encoded = dump_wire(item);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        *bytes += std::get<0>(encoded);
        return {};
    }
    if (!item->is_object())
        return invalid_shape_request("marker item is not an object");
    if (auto error = validate_wire_json(item))
        return request_ir_failure(error->kind, std::string(error->diagnostic));
    auto before = offsets->size();
    *bytes += '{';
    bool first = true;
    for (auto it = item->begin(); it != item->end(); ++it) {
        if (!first)
            *bytes += ',';
        first = false;
        *bytes += ir::Json(it.key()).dump();
        *bytes += ':';
        auto target = std::find_if(candidates.begin(), candidates.end(),
                                   [key = std::string_view(it.key())](MarkerPath path) {
                                       return marker_lane(path.lane) == key;
                                   });
        if (target == candidates.end()) {
            *bytes += it->dump();
            continue;
        }
        if (!it->is_array())
            return invalid_shape_request("marker block lane is not an array");
        *bytes += '[';
        for (std::size_t i = 0; i < it->size(); ++i) {
            if (i)
                *bytes += ',';
            auto const* block = &(*it)[i];
            *bytes += block->dump();
            for (auto path = candidates.begin(); path != candidates.end(); ++path)
                if (marker_lane(path->lane) == it.key() && path->block == i) {
                    if (!marker_block(block) || bytes->back() != '}')
                        return invalid_shape_request("invalid cache marker target");
                    offsets->push_back({*path, bytes->size() - 1});
                }
        }
        *bytes += ']';
    }
    *bytes += '}';
    if (offsets->size() - before != candidates.size())
        return invalid_shape_request("cache marker coordinate missing");
    return {};
}

struct MarkerDigestPoint {
    MarkerPath path;
    CacheDigest digest;
    std::string parent_type;
};
inline std::string marker_parent_type(ir::Json const* item) {
    for (auto key : {"type", "role"})
        if (auto found = item->find(key); found != item->end() && found->is_string())
            return found->get<std::string>();
    return "unknown";
}
inline ShapeStatus digest_marker_item(ir::Json const* item, std::span<MarkerPath const> paths,
                                      bool preceding, CacheDigest* rolling,
                                      std::vector<MarkerDigestPoint>* snapshots) {
    if (preceding && !rolling->append(","))
        return cache_digest_refused();
    auto canonical = sorted_cache_json(item);
    if (std::holds_alternative<Failure>(canonical))
        return std::get<Failure>(transfer::move(canonical));
    auto const* full = &std::get<0>(canonical);
    for (auto path : paths) {
        auto lane = item->find(marker_lane(path.lane));
        if (lane == item->end() || !lane->is_array() || path.block >= lane->size())
            return invalid_shape_request("cache digest coordinate missing");
        auto snapshot = *rolling;
        if (path.block + 1 == lane->size()) {
            if (!snapshot.append(*full))
                return cache_digest_refused();
        } else {
            // An interior marker retains the item's other fields and only cuts
            // the selected array, exactly as the portable provider-prefix rule.
            auto truncated = *item;
            auto* blocks = &truncated[marker_lane(path.lane)];
            blocks->erase(blocks->begin() + static_cast<ir::Json::difference_type>(path.block + 1),
                          blocks->end());
            auto bytes = CanonicalValue{transfer::move(truncated)}.encode();
            if (std::holds_alternative<Failure>(bytes))
                return std::get<Failure>(transfer::move(bytes));
            if (!snapshot.append(std::get<0>(bytes)))
                return cache_digest_refused();
        }
        snapshots->push_back({path, snapshot, marker_parent_type(item)});
    }
    if (!rolling->append(*full))
        return cache_digest_refused();
    return {};
}
// A request-local owner for both physical offsets and digest checkpoints.
// The canonical hash and the outgoing JSON use the same set of markers.
struct MarkerRun {
    CacheDigest rolling;
    std::vector<MarkerPath> paths;
    std::vector<MarkerDigestPoint> points;
    std::string bytes;
    std::vector<MarkerOffset> offsets;
    MarkerRun(CacheDigest base, std::vector<MarkerPath> selected)
        : rolling(base), paths(transfer::move(selected)) {
        points.reserve(paths.size());
    }
    ShapeStatus visit(ir::Json const* value, std::size_t index, bool emit, bool hash) {
        auto selected = std::ranges::equal_range(paths, index, {}, &MarkerPath::item);
        if (emit) {
            if (index)
                bytes += ',';
            if (auto error = append_marker_item(value, std::span(selected.begin(), selected.end()),
                                                &bytes, &offsets))
                return error;
        }
        if (hash)
            return digest_marker_item(value, std::span(selected.begin(), selected.end()),
                                      index != 0, &rolling, &points);
        return {};
    }
};
// Digest checkpoints are constructible but never assigned. Keep the common
// unchanged and suffix-only cases in place. Only a hole needs new storage.
template <class Row, class Keep> void retain_markers(std::vector<Row>* rows, Keep keep) {
    static_assert(std::is_nothrow_move_constructible_v<Row>);
    while (!rows->empty() && !keep(rows->back().path))
        rows->pop_back();
    if (std::ranges::all_of(*rows, keep, &Row::path))
        return;
    auto source = std::exchange(*rows, {});
    rows->reserve(source.size());
    for (auto row : transfer::Drain{transfer::move(source)})
        if (keep(row.path))
            rows->push_back(transfer::move(row));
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
    std::optional<http::UploadChunk> fragment_;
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
        retain_markers(
            &sites_, [possible](MarkerPath p) { return std::ranges::binary_search(possible, p); });
    }
    static ir::Json* target(ir::Json* items, std::size_t frozen, MarkerPath path) {
        if (path.item < frozen || path.item - frozen >= items->size() || !items->is_array())
            return nullptr;
        auto* item = &((*items)[path.item - frozen]);
        if (!item->is_object())
            return nullptr;
        auto lane = item->find(marker_lane(path.lane));
        if (lane == item->end() || !lane->is_array() || path.block >= lane->size() ||
            !marker_block(&((*lane)[path.block])))
            return nullptr;
        return std::addressof((*lane)[path.block]);
    }

  public:
    MarkerProjection(MarkerPolicy policy, StrategyAccess strategy) noexcept
        : index_(policy, transfer::move(strategy)) {}
    void observe(ir::MessageView message, std::optional<MarkerPath> last,
                 std::optional<MarkerPath> continuity, std::optional<ir::Region> region_override) {
        index_.observe(message, last, continuity, region_override);
    }
    void invalidate_spans() {
        index_.invalidate_spans();
    }
    void window(bool preserves_spans) {
        index_.window(preserves_spans);
    }
    [[nodiscard]] MarkerPolicy policy() const noexcept {
        return index_.policy();
    }
    [[nodiscard]] bool stopped() const noexcept {
        return index_.stopped();
    }
    [[nodiscard]] std::size_t selected_count() const {
        return index_.select().paths.size();
    }
    ShapeStatus begin(bool include, bool track_digest) noexcept {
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
        retain_markers(&sites_, [first](MarkerPath p) { return p.item < first; });
        if (frozen == digest_items_)
            return {};
        if (!track_digest_) {
            if (frozen > digest_items_)
                return invalid_shape_request("cache marker rollback extent");
            digest_items_ = frozen;
            return {};
        }
        auto found = std::ranges::find(rollback_, frozen, &DigestCheckpoint::items);
        if (frozen > digest_items_ || found == rollback_.end())
            return invalid_shape_request("cache digest rollback coordinate missing");
        frozen_digest_.restore(&found->state);
        digest_items_ = frozen;
        auto retained = static_cast<std::size_t>(found - rollback_.begin());
        while (rollback_.size() > retained)
            rollback_.pop_back();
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
        for (auto i = begin; i < end; ++i)
            starts.push_back(starts.back() + old[i].bytes().size());
        std::vector<std::size_t> ends;
        std::size_t total = 0;
        for (auto chunk = packed.begin(); chunk != packed.end(); ++chunk) {
            total += chunk->bytes().size();
            ends.push_back(total);
        }
        if (total != starts.back())
            return invalid_shape_request("cache marker packed extent changed");
        for (auto site = sites_.cbegin(); site != sites_.cend(); ++site)
            if (site->chunk_index >= old.size() || site->source != old[site->chunk_index] ||
                site->offset > site->source.bytes().size())
                return invalid_shape_request("cache marker packed coordinate changed");
        auto previous = std::exchange(sites_, {});
        sites_.reserve(previous.size());
        for (auto site : transfer::Drain{transfer::move(previous)}) {
            if (site.chunk_index < begin || site.chunk_index >= end) {
                if (site.chunk_index >= end)
                    site.chunk_index = begin + packed.size() + (site.chunk_index - end);
                sites_.push_back(transfer::move(site));
                continue;
            }
            const auto logical = starts[site.chunk_index - begin] + site.offset;
            auto it = std::lower_bound(ends.begin(), ends.end(), logical);
            if (it == ends.end())
                return invalid_shape_request("cache marker packed offset changed");
            const auto block = static_cast<std::size_t>(it - ends.begin());
            sites_.push_back({site.path, begin + block, logical - (block ? ends[block - 1] : 0),
                              packed[block], site.digest, std::exchange(site.parent_type, {})});
        }
        return {};
    }
    // Record source coordinates while sealing the newly frozen items. Existing
    // chunks and their exact pins are never re-read or re-serialized.
    ShapeStatus freeze(std::vector<http::UploadChunk>* chunks, std::size_t* frozen,
                       ir::Json const* values, std::size_t start, std::size_t count,
                       WireStorage* storage, bool removable) {
        auto possible = index_.possible_paths();
        prune(possible);
        if (!count)
            return {};
        if (!begun_ || digest_items_ != *frozen)
            return invalid_shape_request("cache digest frozen extent changed");
        if (!values->is_array() || start > values->size() || count > values->size() - start ||
            count > std::numeric_limits<std::size_t>::max() - *frozen)
            return invalid_shape_request("marker frozen item extent");
        MarkerRun run{frozen_digest_, transfer::move(possible)};
        run.offsets.reserve(run.paths.size());
        if (!removable)
            rollback_.clear();
        for (std::size_t i = 0; i < count; ++i) {
            auto item = *frozen + i;
            if (removable && track_digest_)
                rollback_.push_back({item, run.rolling});
            if (auto error = run.visit(&(*values)[start + i], item, true, track_digest_))
                return error;
        }
        auto sealed = storage->seal(std::exchange(run.bytes, {}));
        if (!sealed)
            return failure(FailureKind::unavailable, Extent::not_submitted,
                           "marker projection storage refused");
        if (!run.offsets.empty() && !fragment_) {
            auto sealed_fragment =
                storage->seal(",\"prompt_cache_breakpoint\":{\"mode\":\"explicit\"}");
            if (!sealed_fragment)
                return failure(FailureKind::unavailable, Extent::not_submitted,
                               "marker wire fragment storage refused");
            fragment_.emplace(transfer::move(sealed_fragment));
        }
        for (auto site = run.offsets.cbegin(); site != run.offsets.cend(); ++site) {
            if (track_digest_) {
                auto proof = std::ranges::find(run.points, site->path, &MarkerDigestPoint::path);
                if (proof == run.points.end())
                    return invalid_shape_request("cache digest slot missing");
                sites_.push_back({site->path, chunks->size(), site->offset, sealed, proof->digest,
                                  proof->parent_type});
            } else
                sites_.push_back({site->path, chunks->size(), site->offset, sealed, {}, {}});
        }
        chunks->push_back(transfer::move(sealed));
        *frozen += count;
        frozen_digest_.restore(&run.rolling);
        digest_items_ = *frozen;
        return {};
    }
    ShapeResult<CacheMarkerEvidence> describe(ir::Json const* body, std::size_t frozen,
                                              bool instructions_suffix, bool placeholder) const {
        if (!track_digest_ || !begun_ || digest_items_ != frozen || !body->contains("input") ||
            !body->at("input").is_array() || !body->contains("prompt_cache_key") ||
            !body->at("prompt_cache_key").is_string() || body->contains("include") != include_)
            return invalid_shape_request("cache boundary root changed");
        if (include_ && body->at("include") != ir::Json::array({"reasoning.encrypted_content"}))
            return invalid_shape_request("cache boundary include changed");
        ir::Json suffix_fields = ir::Json::object();
        for (auto it = body->begin(); it != body->end(); ++it) {
            auto const* key = &it.key();
            if (*key == "input" || *key == "include" || *key == "max_output_tokens" ||
                *key == "temperature" || *key == "prompt_cache_key" || *key == "session_id" ||
                *key == "prompt_cache_options" || (instructions_suffix && *key == "instructions"))
                continue;
            if (*key < "input")
                return invalid_shape_request("cache boundary unexpected leading field");
            wire_json::put(&suffix_fields, *key, *it);
        }
        auto encoded_suffix = CanonicalValue{transfer::move(suffix_fields)}.encode();
        if (std::holds_alternative<Failure>(encoded_suffix))
            return std::get<Failure>(transfer::move(encoded_suffix));
        auto const* encoded = &std::get<0>(encoded_suffix);
        std::string suffix = "]";
        if (encoded->size() > 2) {
            suffix += ',';
            suffix.append(*encoded, 1, encoded->size() - 2);
        }
        suffix += '}';
        auto selection = index_.select();
        auto selected = std::exchange(selection.paths, {});
        auto needed = selected;
        if (auto frontier = index_.frontier();
            frontier && !std::binary_search(needed.begin(), needed.end(), *frontier)) {
            needed.push_back(*frontier);
            std::sort(needed.begin(), needed.end());
        }
        MarkerRun run{frozen_digest_, transfer::move(needed)};
        auto const* tail = &body->at("input");
        for (std::size_t i = 0; i < tail->size(); ++i)
            if (auto error = run.visit(&tail->at(i), frozen + i, false, true))
                return *transfer::move(error);
        if (!run.rolling.append(suffix))
            return cache_digest_refused();
        auto policy = index_.policy();
        CacheMarkerEvidence result{policy.mode,
                                   policy.gateway,
                                   policy.limit,
                                   body->at("prompt_cache_key").get<std::string>(),
                                   0,
                                   placeholder ? 0 : run.rolling.token_estimate(),
                                   instructions_suffix,
                                   {}};
        result.points.reserve(selected.size());
        for (auto path : run.paths) {
            std::optional<CacheDigest> digest;
            std::string parent_type;
            if (path.item < frozen) {
                auto found = std::ranges::find(sites_, path, &FrozenMarkerSite::path);
                if (found != sites_.end()) {
                    digest.emplace(found->digest);
                    parent_type.assign(found->parent_type);
                }
            } else {
                auto found = std::ranges::find(run.points, path, &MarkerDigestPoint::path);
                if (found != run.points.end()) {
                    digest.emplace(found->digest);
                    parent_type.assign(found->parent_type);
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
            if (std::holds_alternative<Failure>(fingerprint))
                return std::get<Failure>(transfer::move(fingerprint));
            result.points.push_back({index_.label(path, selected.back(), selection.anchor),
                                     path.lane, path.item, path.block, owner->position,
                                     owner->closed_anchor, owner->message_id,
                                     std::get<0>(transfer::move(fingerprint)), estimate,
                                     transfer::move(parent_type), owner->continuity_only});
        }
        return result;
    }
    // Apply only to a request-local projection. The stable cached state keeps
    // the canonical unmarked backing pins and the bounded candidate index.
    ShapeStatus apply(ir::Json* tail, std::vector<http::UploadChunk>* chunks,
                      std::size_t frozen) const {
        auto selection = index_.select();
        auto selected = transfer::move(selection).paths;
        std::vector<MarkerPath> targets;
        std::vector<http::UploadInsertion> patches;
        patches.reserve(selected.size());
        targets.reserve(selected.size());
        for (auto path : selected) {
            if (path.item >= frozen) {
                if (!target(tail, frozen, path))
                    return invalid_shape_request("cache marker tail target missing");
                targets.push_back(path);
                continue;
            }
            auto site = std::ranges::find(sites_, path, &FrozenMarkerSite::path);
            if (site == sites_.end())
                return invalid_shape_request("cache marker frozen target missing");
            if (!fragment_)
                return invalid_shape_request("cache marker fragment missing");
            patches.push_back({site->chunk_index, site->offset, site->source, *fragment_});
        }
        if (!patches.empty()) {

            std::ranges::sort(patches, {}, &http::UploadInsertion::position);
            if (http::insert_upload_chunks_into(chunks, patches))
                return invalid_shape_request("cache marker frozen coordinate changed");
        }
        for (auto path : targets)
            wire_json::put(target(tail, frozen, path), "prompt_cache_breakpoint",
                           {{"mode", "explicit"}});
        return {};
    }
};

}
