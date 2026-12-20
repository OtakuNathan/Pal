#pragma once
#include "cache_marker.hpp"
#include "frozen_projection.hpp"

namespace pal::native_v1::model::shapes {

// Chat spans address merged rows, not semantic messages. Keep raw merge seams
// and normalized immutable wire separate; a marker never changes the raw row
// or a retained backing allocation.
inline void normalize_chat_marker_row(ir::Json& row) {
    auto content = row.find("content");
    if (content != row.end() && content->is_string()) {
        ir::Json block = {{"type", "text"}};
        block["text"] = std::move(*content);
        *content = ir::Json::array();
        content->push_back(std::move(block));
    }
}

struct ChatMarkerSite {
    MarkerPath path;
    std::size_t chunk_index, offset;
    http::UploadChunk source;
};

inline std::span<MarkerPath const> chat_item_paths(std::span<MarkerPath const> paths,
                                                   std::size_t item) noexcept {
    auto first = std::lower_bound(paths.begin(), paths.end(), item,
                                  [](auto const& path, auto value) { return path.item < value; });
    auto last = std::upper_bound(first, paths.end(), item,
                                 [](auto value, auto const& path) { return value < path.item; });
    return {first, last};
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
        : storage_(std::move(storage)), chunks_(std::move(chunks)), sites_(std::move(sites)) {}
    void text(std::string_view value) {
        pending_.append(value);
    }
    ShapeStatus json(ir::Json const& value) {
        auto encoded = dump_wire(value);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        pending_ += std::get<0>(encoded);
        return {};
    }
    ShapeStatus flush() {
        if (pending_.empty()) {
            if (!offsets_.empty())
                return invalid_shape_request("chat marker empty segment");
            return {};
        }
        auto sealed = storage_.write([bytes = std::move(pending_)](WireStorage& storage) mutable {
            return seal_bytes(storage, std::move(bytes));
        });
        if (auto* error = std::get_if<Failure>(&sealed))
            return std::move(*error);
        auto chunk = std::move(std::get<0>(sealed));
        auto base = chunks_.borrow_ro().read([](auto const& chunks) { return chunks.size(); });
        sites_.write([base, points = std::span(offsets_), &chunk](auto& sites) {
            for (auto const& point : points)
                sites.push_back({point.path, base, point.offset, chunk});
        });
        chunks_.write([chunk = std::move(chunk)](auto& chunks) mutable {
            chunks.push_back(std::move(chunk));
        });
        pending_.clear();
        offsets_.clear();
        return {};
    }
    ShapeStatus existing(std::span<http::UploadChunk const> chunks,
                         std::span<ChatMarkerSite const> sites = {}) {
        if (auto error = flush())
            return error;
        auto base = chunks_.borrow_ro().read([](auto const& values) { return values.size(); });
        if (chunks.size() > std::numeric_limits<std::size_t>::max() - base)
            return invalid_shape_request("chat marker chunk extent");
        for (auto const& site : sites)
            if (site.chunk_index >= chunks.size() || site.source != chunks[site.chunk_index])
                return invalid_shape_request("chat marker seam source changed");
        sites_.write([base, sites](auto& values) {
            for (auto const& site : sites)
                values.push_back({site.path, base + site.chunk_index, site.offset, site.source});
        });
        chunks_.write(
            [chunks](auto& values) { values.insert(values.end(), chunks.begin(), chunks.end()); });
        return {};
    }
    ShapeStatus block(ir::Json const& block, MarkerPath path,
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
    ShapeStatus row(ir::Json& raw, std::size_t item, std::span<MarkerPath const> candidates,
                    ItemSeam const* seam = nullptr,
                    std::span<ChatMarkerSite const> seam_sites = {}) {
        if (!seam) {
            normalize_chat_marker_row(raw);
            return append_marker_item(raw, candidates, pending_, offsets_);
        }
        if (!raw.is_object() || !raw.contains("content"))
            return invalid_shape_request("chat marker seam row");
        text("{");
        bool first = true;
        for (auto it = raw.begin(); it != raw.end(); ++it) {
            if (!first)
                text(",");
            first = false;
            if (auto error = json(ir::Json(it.key())))
                return error;
            text(":");
            if (it.key() != "content") {
                if (auto error = json(*it))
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
                    if (auto error = block((*it)[i], {item, MarkerLane::content, seam->blocks + i},
                                           candidates))
                        return error;
                }
                text("]");
            } else {
                if (!it->is_string() || !seam_sites.empty())
                    return invalid_shape_request("chat marker string seam type");
                text("[{\"type\":\"text\",\"text\":\"");
                if (auto error = existing(seam->frozen))
                    return error;
                auto encoded = dump_wire(*it);
                if (auto* error = std::get_if<Failure>(&encoded))
                    return std::move(*error);
                auto const& value = std::get<0>(encoded);
                text(std::string_view(value).substr(1, value.size() - 2));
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
    ShapeStatus freeze(WireArray& lane, std::size_t base, bool keep_last,
                       std::span<MarkerPath const> candidates, WireStorage& storage) {
        auto prune = [&](auto& sites) {
            std::erase_if(sites, [&](auto const& site) {
                return !std::binary_search(candidates.begin(), candidates.end(), site.path);
            });
        };
        prune(sites_);
        prune(seam_sites_);
        if (!lane.tail.is_array() ||
            lane.frozen_items > std::numeric_limits<std::size_t>::max() - base ||
            lane.tail.size() > std::numeric_limits<std::size_t>::max() - base - lane.frozen_items)
            return invalid_shape_request("chat marker row extent");
        auto count = lane.tail.size() - (keep_last && !lane.tail.empty() ? 1 : 0);
        if (count) {
            ChatMarkerWriter writer(lease::access::make_rw(storage),
                                    lease::access::make_rw(lane.frozen),
                                    lease::access::make_rw(sites_));
            for (std::size_t i = 0; i < count; ++i) {
                auto item = base + lane.frozen_items + i;
                if (lane.frozen_items || i)
                    writer.text(",");
                auto seam = i == 0 && lane.seam ? &*lane.seam : nullptr;
                if (auto error =
                        writer.row(lane.tail[i], item, chat_item_paths(candidates, item), seam,
                                   seam ? std::span<ChatMarkerSite const>(seam_sites_)
                                        : std::span<ChatMarkerSite const>{}))
                    return error;
            }
            if (auto error = writer.flush())
                return error;
            lane.frozen_items += count;
            lane.seam.reset();
            seam_sites_.clear();
        }
        if (!keep_last || lane.tail.empty()) {
            lane.tail = ir::Json::array();
            lane.seam.reset();
            seam_sites_.clear();
            return {};
        }
        auto last = std::move(lane.tail.back());
        lane.tail = ir::Json::array();
        lane.tail.push_back(std::move(last));
        auto content = lane.tail.front().find("content");
        if (content != lane.tail.front().end() && content->is_array()) {
            if (!lane.seam)
                lane.seam.emplace(ItemSeam{SpliceKind::array, {}, 0, false, {}});
            if (lane.seam->kind != SpliceKind::array ||
                content->size() > std::numeric_limits<std::size_t>::max() - lane.seam->blocks)
                return invalid_shape_request("chat marker array seam extent");
            auto& seam = *lane.seam;
            auto item = base + lane.frozen_items;
            ChatMarkerWriter writer(lease::access::make_rw(storage),
                                    lease::access::make_rw(seam.frozen),
                                    lease::access::make_rw(seam_sites_));
            for (std::size_t i = 0; i < content->size(); ++i) {
                if (seam.blocks || i)
                    writer.text(",");
                if (auto error =
                        writer.block((*content)[i], {item, MarkerLane::content, seam.blocks + i},
                                     chat_item_paths(candidates, item)))
                    return error;
            }
            if (auto error = writer.flush())
                return error;
            seam.blocks += content->size();
            *content = ir::Json::array();
            return {};
        }
        if (!seam_sites_.empty())
            return invalid_shape_request("chat marker seam content changed");
        // The existing raw string seam keeps escaped prefix/trailing bytes and
        // the portable whitespace-merge semantics. Its marker slot is resolved
        // only when the final normalized text block is closed.
        return lane.freeze(storage, true, true);
    }
    ShapeResult<std::size_t> apply(WireArray& lane, std::span<MarkerPath const> selected,
                                   http::UploadChunk const& fragment) const {
        std::vector<http::UploadInsertion> patches;
        patches.reserve(selected.size());
        for (auto const& site : sites_)
            if (std::binary_search(selected.begin(), selected.end(), site.path))
                patches.push_back({site.chunk_index, site.offset, site.source, fragment});
        if (patches.empty())
            return std::size_t{0};
        std::sort(patches.begin(), patches.end(), [](auto const& a, auto const& b) {
            return std::pair{a.chunk_index, a.offset} < std::pair{b.chunk_index, b.offset};
        });
        auto patched = http::insert_upload_chunks(http::ChunkBody{std::move(lane.frozen)}, patches);
        if (!std::holds_alternative<http::ChunkBody>(patched))
            return invalid_shape_request("chat marker frozen coordinate changed");
        lane.frozen = std::move(std::get<http::ChunkBody>(patched).chunks);
        return patches.size();
    }
};

class ChatMarkerProjection {
    MarkerIndex index_;
    ChatMarkerLane head_, body_;
    http::UploadChunk fragment_;

    ShapeStatus ensure_fragment(WireStorage& storage) {
        if (fragment_)
            return {};
        auto sealed = seal_bytes(storage, ",\"prompt_cache_breakpoint\":{\"mode\":\"explicit\"}");
        if (auto* error = std::get_if<Failure>(&sealed))
            return std::move(*error);
        fragment_ = std::move(std::get<0>(sealed));
        return {};
    }
    static ShapeStatus append_contiguous(ir::Json& out, WireArray& lane, std::size_t base,
                                         std::span<MarkerPath const> selected,
                                         std::size_t& applied) {
        if (lane.sealed())
            return invalid_shape_request("chat marker contiguous sealed source");
        for (std::size_t i = 0; i < lane.tail.size(); ++i) {
            auto row = std::move(lane.tail[i]);
            normalize_chat_marker_row(row);
            for (auto path : chat_item_paths(selected, base + i)) {
                auto content = row.find("content");
                if (path.lane != MarkerLane::content || content == row.end() ||
                    !content->is_array() || path.block >= content->size() ||
                    !marker_block((*content)[path.block]))
                    return invalid_shape_request("chat marker contiguous target missing");
                (*content)[path.block]["prompt_cache_breakpoint"] = {{"mode", "explicit"}};
                ++applied;
            }
            out.push_back(std::move(row));
        }
        lane.tail = ir::Json::array();
        return {};
    }

  public:
    ChatMarkerProjection(MarkerPolicy policy, StrategyAccess strategy) noexcept
        : index_(policy, std::move(strategy)) {}
    MarkerIndex& index() noexcept {
        return index_;
    }
    MarkerPolicy policy() const noexcept {
        return index_.policy();
    }
    ShapeStatus freeze(WireArray& head, WireArray& body, WireStorage& storage, bool body_seam) {
        auto candidates = index_.possible_paths();
        if (auto error = head_.freeze(head, 0, true, candidates, storage))
            return error;
        if (auto error = body_.freeze(body, head.frozen_items + head.tail.size(), body_seam,
                                      candidates, storage))
            return error;
        if (!candidates.empty())
            return ensure_fragment(storage);
        return {};
    }
    ShapeStatus finish_frozen(WireArray& head, WireArray& body, std::size_t original_head,
                              WireStorage& storage) {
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
        auto a = head_.apply(head, head_paths, fragment_);
        if (auto* error = std::get_if<Failure>(&a))
            return std::move(*error);
        auto b = body_.apply(body, selected, fragment_);
        if (auto* error = std::get_if<Failure>(&b))
            return std::move(*error);
        if (std::get<0>(a) + std::get<0>(b) != selected.size())
            return invalid_shape_request("chat marker frozen targets missing");
        return {};
    }
    ShapeStatus finish_contiguous(ir::Json& out, WireArray& head, WireArray& body,
                                  std::size_t original_head) {
        auto selected = index_.select().paths;
        std::size_t applied = 0;
        auto head_paths =
            original_head ? std::span<MarkerPath const>(selected) : std::span<MarkerPath const>{};
        if (auto error = append_contiguous(out, head, 0, head_paths, applied))
            return error;
        if (auto error = append_contiguous(out, body, original_head, selected, applied))
            return error;
        if (applied != selected.size())
            return invalid_shape_request("chat marker contiguous targets missing");
        return {};
    }
};
}
