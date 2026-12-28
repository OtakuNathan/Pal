#pragma once
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "marker_digest.hpp"
#include "frozen_projection.hpp"
#include <map>

namespace pal::native_v1::model::shapes {
// Provider-neutral proof coordinates, plus shape-owned zero-copy wire
// offsets. A frozen segment is immutable and shared only by projection
// snapshots; it never owns parent authority or mutable model state.
struct WireParentPoint {
    ParentCoordinate coordinate;
    std::optional<std::pair<std::size_t, std::size_t>> cut;
};
using WireParentPoints = std::map<std::string, WireParentPoint, std::less<>>;
struct WireInputLineage {
    CacheDigest input;
    std::size_t items = 0;
    std::vector<flux_foundry::lite_ptr<const WireParentPoints>> frozen_points;
    std::vector<WireParentPoint> tail_points;

    bool initialize() noexcept {
        return input.initialize();
    }
    static ShapeStatus append_item(lease::access::exclusive_access<CacheDigest> digest,
                                   ir::Json const* value) {
        auto encoded = sorted_cache_json(value);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        if (!digest->append("\n") || !digest->append(std::get<0>(encoded)))
            return cache_digest_refused();
        return {};
    }
    ShapeStatus step(ir::Json const* value) {
        if (items == std::numeric_limits<std::size_t>::max())
            return invalid_shape_request("wire parent lineage item count overflow");
        if (auto error = append_item(lease::access::make_rw(input), value))
            return error;
        ++items;
        return {};
    }
    ShapeStatus mark(std::string message_id) {
        auto digest = input.hex();
        if (std::holds_alternative<Failure>(digest))
            return std::get<Failure>(transfer::move(digest));
        tail_points.push_back(
            {{transfer::move(message_id), items, std::get<0>(transfer::move(digest))}, {}});
        return {};
    }
    std::optional<WireParentPoint> find(std::string id) const {
        for (auto it = tail_points.rbegin(); it != tail_points.rend(); ++it)
            if (it->coordinate.message_id == id)
                return *it;
        for (auto it = frozen_points.rbegin(); it != frozen_points.rend(); ++it) {
            auto point = (*it)->find(id);
            if (point != (*it)->end())
                return point->second;
        }
        return {};
    }
    ShapeStatus freeze(WireArray* steps, WireStorage* storage) {
        // Serialize each new item exactly once, retaining the byte coordinate
        // at every eligible assistant boundary in the newly sealed segment.

        if (steps->tail.empty())
            return {};
        if (steps->seam || steps->frozen_items > items ||
            steps->tail.size() != items - steps->frozen_items)
            return invalid_shape_request("wire parent lineage projection extent");
        std::string bytes;
        WireParentPoints points;
        std::size_t point = 0;
        for (std::size_t i = 0; i < steps->tail.size(); ++i) {
            if (steps->frozen_items || i)
                bytes.push_back(',');
            auto encoded = dump_wire(&steps->tail[i]);
            if (std::holds_alternative<Failure>(encoded))
                return std::get<Failure>(transfer::move(encoded));
            bytes += std::get<0>(encoded);
            auto count = steps->frozen_items + i + 1;
            while (point < tail_points.size() && tail_points[point].coordinate.items == count) {
                auto value = std::exchange(tail_points[point++], {});
                value.cut.emplace(steps->frozen.size(), bytes.size());
                auto id = value.coordinate.message_id;
                if (!points.emplace(transfer::move(id), transfer::move(value)).second)
                    return invalid_shape_request("duplicate wire parent lineage identity");
            }
        }
        if (point != tail_points.size())
            return invalid_shape_request("wire parent lineage coordinate missing");
        auto chunk = seal_bytes(storage, transfer::move(bytes));
        if (std::holds_alternative<Failure>(chunk))
            return std::get<Failure>(transfer::move(chunk));
        steps->frozen.push_back(std::get<0>(transfer::move(chunk)));
        steps->frozen_items = items;
        wire_json::replace(&steps->tail, ir::Json::array());
        tail_points.clear();
        if (!points.empty()) {
            auto pin = flux_foundry::make_lite_ptr<const WireParentPoints>(transfer::move(points));
            if (!pin)
                return failure(FailureKind::unavailable, Extent::not_submitted,
                               "wire parent pin allocation refused");
            frozen_points.push_back(transfer::move(pin));
        }
        return {};
    }
};
struct WireParentRoot {
    ir::Json fields;
    ShapeResult<std::string> digest() const {
        auto encoded = sorted_cache_json(&fields);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        CacheDigest root;
        if (!root.initialize() || !root.append(std::get<0>(encoded)))
            return cache_digest_refused();
        return root.hex();
    }
};
inline ShapeResult<std::vector<http::UploadChunk>>
wire_parent_suffix(std::vector<http::UploadChunk> chunks, std::pair<std::size_t, std::size_t> cut) {
    auto [index, offset] = cut;
    if (index >= chunks.size() || offset > chunks[index].bytes().size())
        return invalid_shape_request("wire parent suffix coordinate");
    while (index < chunks.size() && offset == chunks[index].bytes().size()) {
        ++index;
        offset = 0;
    }
    if (index == chunks.size())
        return std::vector<http::UploadChunk>{};
    auto bytes = chunks[index].bytes();
    if (bytes[offset] != ',')
        return invalid_shape_request("wire parent suffix separator");
    if (offset + 1 >= bytes.size() || !chunks[index].remove_prefix(offset + 1))
        return invalid_shape_request("wire parent suffix pin");
    chunks.erase(chunks.begin(), chunks.begin() + static_cast<std::ptrdiff_t>(index));
    return chunks;
}
}
