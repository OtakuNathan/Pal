#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "cache_marker.hpp"
#include "frozen_projection.hpp"

namespace pal::native_v1::model::shapes {

// Chat spans address merged rows, not semantic messages. Keep raw merge seams
// and normalized immutable wire separate; a marker never changes the raw row
// or a retained backing allocation.
inline void normalize_chat_marker_row(ir::Json* row) {
    auto content = row->find("content");
    if (content != row->end() && content->is_string()) {
        ir::Json block = {{"type", "text"}};
        wire_json::put(&block, "text", std::exchange(*content, {}));
        wire_json::replace(&*content, ir::Json::array());
        content->push_back(transfer::move(block));
    }
}

struct ChatMarkerSite {
    MarkerPath path;
    std::size_t chunk_index, offset;
    http::UploadChunk source;
};

inline std::span<MarkerPath const> chat_item_paths(std::span<MarkerPath const> paths,
                                                   std::size_t item) noexcept {
    auto selected = std::ranges::equal_range(paths, item, {}, &MarkerPath::item);
    return {selected.begin(), selected.end()};
}

// Only a synchronous request-local writer. The output inventory contains
// immutable resident storage pins and checked block-closing offsets.
class ChatMarkerWriter {
    lease::access::exclusive_access<WireStorage> storage_;
    lease::access::exclusive_access<std::vector<http::UploadChunk>> chunks_;
    lease::access::exclusive_access<std::vector<ChatMarkerSite>> sites_;
    std::string pending_;
    std::vector<MarkerOffset> offsets_;

  public:
    ChatMarkerWriter(lease::access::exclusive_access<WireStorage> storage,
                     lease::access::exclusive_access<std::vector<http::UploadChunk>> chunks,
                     lease::access::exclusive_access<std::vector<ChatMarkerSite>> sites)
        : storage_(transfer::move(storage)), chunks_(transfer::move(chunks)),
          sites_(transfer::move(sites)) {}
    void text(std::string_view value) {
        pending_.append(value);
    }
    ShapeStatus json(ir::Json const* value) {
        auto encoded = dump_wire(value);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        pending_ += std::get<0>(encoded);
        return {};
    }
    ShapeStatus flush() {
        if (pending_.empty()) {
            if (!offsets_.empty())
                return invalid_shape_request("chat marker empty segment");
            return {};
        }
        auto sealed = require_seal(storage_->seal(std::exchange(pending_, {})));
        if (std::holds_alternative<Failure>(sealed))
            return std::get<Failure>(transfer::move(sealed));
        auto chunk = std::get<0>(transfer::move(sealed));
        auto base = chunks_.borrow_ro()->size();
        for (auto point : offsets_)
            sites_->push_back({point.path, base, point.offset, chunk});
        chunks_->push_back(transfer::move(chunk));
        offsets_.clear();
        return {};
    }
    ShapeStatus existing(std::span<http::UploadChunk const> chunks,
                         std::span<ChatMarkerSite const> sites = {}) {
        if (auto error = flush())
            return error;
        auto base = chunks_.borrow_ro()->size();
        if (chunks.size() > std::numeric_limits<std::size_t>::max() - base)
            return invalid_shape_request("chat marker chunk extent");
        for (auto site = sites.begin(); site != sites.end(); ++site)
            if (site->chunk_index >= chunks.size() || site->source != chunks[site->chunk_index])
                return invalid_shape_request("chat marker seam source changed");
        for (auto site = sites.begin(); site != sites.end(); ++site)
            sites_->push_back({site->path, base + site->chunk_index, site->offset, site->source});
        for (auto chunk : chunks)
            chunks_->push_back(transfer::move(chunk));
        return {};
    }
    ShapeStatus block(ir::Json const* block, MarkerPath path,
                      std::span<MarkerPath const> candidates) {
        if (auto error = json(block))
            return error;
        if (std::binary_search(candidates.begin(), candidates.end(), path)) {
            if (!marker_block(block) || pending_.empty() || pending_.back() != '}')
                return invalid_shape_request("chat marker block target");
            offsets_.push_back({path, pending_.size() - 1});
        }
        return {};
    }
    ShapeStatus row(ir::Json* raw, std::size_t item, std::span<MarkerPath const> candidates,
                    ItemSeam const* seam = nullptr,
                    std::span<ChatMarkerSite const> seam_sites = {}) {
        if (!seam) {
            normalize_chat_marker_row(raw);
            return append_marker_item(raw, candidates, &pending_, &offsets_);
        }
        if (!raw->is_object() || !raw->contains("content"))
            return invalid_shape_request("chat marker seam row");
        text("{");
        bool first = true;
        for (auto it = raw->begin(); it != raw->end(); ++it) {
            if (!first)
                text(",");
            first = false;
            auto key_token = ir::Json(it.key());
            if (auto error = validate_wire_json(&key_token))
                return request_ir_failure(error->kind, std::string(error->diagnostic));
            text(key_token.dump());
            text(":");
            if (it.key() != "content") {
                if (auto error = json(&*it))
                    return error;
                continue;
            }
            if (seam->kind == SpliceKind::array) {
                if (!it->is_array())
                    return invalid_shape_request("chat marker array seam type");
                text("[");
                if (auto error = existing(seam->frozen, seam_sites))
                    return error;
                if (it->size() > std::numeric_limits<std::size_t>::max() - seam->blocks)
                    return invalid_shape_request("chat marker block extent");
                for (std::size_t i = 0; i < it->size(); ++i) {
                    if (seam->blocks || i)
                        text(",");
                    if (auto error = block(
                            &((*it)[i]), {item, MarkerLane::content, seam->blocks + i}, candidates))
                        return error;
                }
                text("]");
            } else {
                if (!it->is_string() || !seam_sites.empty())
                    return invalid_shape_request("chat marker string seam type");
                text("[{\"type\":\"text\",\"text\":\"");
                if (auto error = existing(seam->frozen))
                    return error;
                auto encoded = dump_wire(&*it);
                if (std::holds_alternative<Failure>(encoded))
                    return std::get<Failure>(transfer::move(encoded));
                auto const* value = &std::get<0>(encoded);
                text(std::string_view(*value).substr(1, value->size() - 2));
                if (seam->trailing)
                    if (auto error = existing(std::span(&*seam->trailing, 1)))
                        return error;
                text("\"}");
                if (std::binary_search(candidates.begin(), candidates.end(),
                                       MarkerPath{item, MarkerLane::content, 0}))
                    offsets_.push_back({{item, MarkerLane::content, 0}, pending_.size() - 1});
                text("]");
            }
        }
        text("}");
        return {};
    }
};

class ChatMarkerLane {
    std::vector<ChatMarkerSite> sites_, seam_sites_;

  public:
    ShapeStatus freeze(WireArray* lane, std::size_t base, bool keep_last,
                       std::span<MarkerPath const> candidates, WireStorage* storage) {
        for (auto sites : {&sites_, &seam_sites_}) {
            auto obsolete = std::ranges::remove_if(
                *sites,
                [candidates](MarkerPath path) {
                    return !std::ranges::binary_search(candidates, path);
                },
                &ChatMarkerSite::path);
            sites->erase(obsolete.begin(), obsolete.end());
        }
        if (!lane->tail.is_array() ||
            lane->frozen_items > std::numeric_limits<std::size_t>::max() - base ||
            lane->tail.size() > std::numeric_limits<std::size_t>::max() - base - lane->frozen_items)
            return invalid_shape_request("chat marker row extent");
        auto count = lane->tail.size() - (keep_last && !lane->tail.empty() ? 1 : 0);
        if (count) {
            ChatMarkerWriter writer(lease::access::make_rw(*storage),
                                    lease::access::make_rw(lane->frozen),
                                    lease::access::make_rw(sites_));
            for (std::size_t i = 0; i < count; ++i) {
                auto item = base + lane->frozen_items + i;
                if (lane->frozen_items || i)
                    writer.text(",");
                auto seam = i == 0 && lane->seam ? &*lane->seam : nullptr;
                if (auto error =
                        writer.row(&lane->tail[i], item, chat_item_paths(candidates, item), seam,
                                   seam ? std::span<ChatMarkerSite const>(seam_sites_)
                                        : std::span<ChatMarkerSite const>{}))
                    return error;
            }
            if (auto error = writer.flush())
                return error;
            lane->frozen_items += count;
            lane->seam.reset();
            seam_sites_.clear();
        }
        if (!keep_last || lane->tail.empty()) {
            wire_json::replace(&lane->tail, ir::Json::array());
            lane->seam.reset();
            seam_sites_.clear();
            return {};
        }
        auto last = std::exchange(lane->tail.back(), {});
        wire_json::replace(&lane->tail, ir::Json::array());
        lane->tail.push_back(transfer::move(last));
        auto content = lane->tail.front().find("content");
        if (content != lane->tail.front().end() && content->is_array()) {
            if (!lane->seam)
                lane->seam.emplace(ItemSeam{SpliceKind::array, {}, 0, false, {}});
            if (lane->seam->kind != SpliceKind::array ||
                content->size() > std::numeric_limits<std::size_t>::max() - lane->seam->blocks)
                return invalid_shape_request("chat marker array seam extent");
            auto* seam = &*lane->seam;
            auto item = base + lane->frozen_items;
            ChatMarkerWriter writer(lease::access::make_rw(*storage),
                                    lease::access::make_rw(seam->frozen),
                                    lease::access::make_rw(seam_sites_));
            for (std::size_t i = 0; i < content->size(); ++i) {
                if (seam->blocks || i)
                    writer.text(",");
                if (auto error = writer.block(&((*content)[i]),
                                              {item, MarkerLane::content, seam->blocks + i},
                                              chat_item_paths(candidates, item)))
                    return error;
            }
            if (auto error = writer.flush())
                return error;
            seam->blocks += content->size();
            wire_json::replace(&*content, ir::Json::array());
            return {};
        }
        if (!seam_sites_.empty())
            return invalid_shape_request("chat marker seam content changed");
        // The existing raw string seam keeps escaped prefix/trailing bytes and
        // the portable whitespace-merge semantics. Its marker slot is resolved
        // only when the final normalized text block is closed.
        return lane->freeze(storage, true, true);
    }
    ShapeResult<std::size_t> apply(WireArray* lane, std::span<MarkerPath const> selected,
                                   http::UploadChunk const* fragment) const {
        std::vector<http::UploadInsertion> patches;
        patches.reserve(selected.size());
        for (auto site = sites_.cbegin(); site != sites_.cend(); ++site)
            if (std::binary_search(selected.begin(), selected.end(), site->path))
                patches.push_back({site->chunk_index, site->offset, site->source, *fragment});
        if (patches.empty())
            return std::size_t{0};
        std::ranges::sort(patches, {}, &http::UploadInsertion::position);
        if (http::insert_upload_chunks_into(&lane->frozen, patches))
            return invalid_shape_request("chat marker frozen coordinate changed");
        return patches.size();
    }
};

class ChatMarkerProjection {
    MarkerIndex index_;
    ChatMarkerLane head_, body_;
    std::optional<http::UploadChunk> fragment_;

    ShapeStatus ensure_fragment(WireStorage* storage) {
        if (fragment_)
            return {};
        auto sealed = seal_bytes(storage, ",\"prompt_cache_breakpoint\":{\"mode\":\"explicit\"}");
        if (std::holds_alternative<Failure>(sealed))
            return std::get<Failure>(transfer::move(sealed));
        fragment_.emplace(std::get<0>(transfer::move(sealed)));
        return {};
    }
    static ShapeResult<std::size_t> append_contiguous(ir::Json* out, WireArray* lane,
                                                      std::size_t base,
                                                      std::span<MarkerPath const> selected) {
        std::size_t applied = 0;
        if (lane->sealed())
            return invalid_shape_request("chat marker contiguous sealed source");
        for (std::size_t i = 0; i < lane->tail.size(); ++i) {
            auto row = std::exchange(lane->tail[i], {});
            normalize_chat_marker_row(&row);
            for (auto path : chat_item_paths(selected, base + i)) {
                auto content = row.find("content");
                if (path.lane != MarkerLane::content || content == row.end() ||
                    !content->is_array() || path.block >= content->size() ||
                    !marker_block(&((*content)[path.block])))
                    return invalid_shape_request("chat marker contiguous target missing");
                wire_json::put(&(*content)[path.block], "prompt_cache_breakpoint",
                               {{"mode", "explicit"}});
                ++applied;
            }
            out->push_back(transfer::move(row));
        }
        wire_json::replace(&lane->tail, ir::Json::array());
        return applied;
    }

  public:
    ChatMarkerProjection(MarkerPolicy policy, StrategyAccess strategy) noexcept
        : index_(policy, transfer::move(strategy)) {}
    void observe(ir::MessageView message, std::optional<MarkerPath> last,
                 std::optional<MarkerPath> continuity = {},
                 std::optional<ir::Region> region_override = {}) {
        index_.observe(message, last, continuity, region_override);
    }
    MarkerPolicy policy() const noexcept {
        return index_.policy();
    }
    ShapeStatus freeze(WireArray* head, WireArray* body, WireStorage* storage, bool body_seam) {
        auto candidates = index_.possible_paths();
        if (auto error = head_.freeze(head, 0, true, candidates, storage))
            return error;
        if (auto error = body_.freeze(body, head->frozen_items + head->tail.size(), body_seam,
                                      candidates, storage))
            return error;
        if (!candidates.empty())
            return ensure_fragment(storage);
        return {};
    }
    ShapeStatus finish_frozen(WireArray* head, WireArray* body, std::size_t original_head,
                              WireStorage* storage) {
        auto selected = index_.select().paths;
        auto head_paths =
            original_head ? std::span<MarkerPath const>(selected) : std::span<MarkerPath const>{};
        if (auto error = head_.freeze(head, 0, false, head_paths, storage))
            return error;
        if (auto error = body_.freeze(body, original_head, false, selected, storage))
            return error;
        if (selected.empty())
            return {};
        if (auto error = ensure_fragment(storage))
            return error;
        auto a = head_.apply(head, head_paths, &*fragment_);
        if (std::holds_alternative<Failure>(a))
            return std::get<Failure>(transfer::move(a));
        auto b = body_.apply(body, selected, &*fragment_);
        if (std::holds_alternative<Failure>(b))
            return std::get<Failure>(transfer::move(b));
        if (std::get<0>(a) + std::get<0>(b) != selected.size())
            return invalid_shape_request("chat marker frozen targets missing");
        return {};
    }
    ShapeStatus finish_contiguous(ir::Json* out, WireArray* head, WireArray* body,
                                  std::size_t original_head) {
        auto selected = index_.select().paths;
        auto head_paths =
            original_head ? std::span<MarkerPath const>(selected) : std::span<MarkerPath const>{};
        auto a = append_contiguous(out, head, 0, head_paths);
        if (std::holds_alternative<Failure>(a))
            return std::get<Failure>(transfer::move(a));
        auto b = append_contiguous(out, body, original_head, selected);
        if (std::holds_alternative<Failure>(b))
            return std::get<Failure>(transfer::move(b));
        if (std::get<0>(a) + std::get<0>(b) != selected.size())
            return invalid_shape_request("chat marker contiguous targets missing");
        return {};
    }
};
}
