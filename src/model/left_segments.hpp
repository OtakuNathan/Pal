#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <vector>

namespace pal::native_v1::model {
// Retain the segment pins, never the Lease or a borrowed span. Both cache
// anchors and compaction must visit these in chronological order.
struct LeftExtension {
    std::vector<ir::MessageBatch> segments;
    bool matched = false;
};
inline LeftExtension left_extension(ir::FrozenLeftRef tail,
                                    ir::FrozenLeftRef::Identity const* cached) {
    LeftExtension output;
    if (!tail)
        return output;
    if (cached && cached->matches(tail))
        return {{}, true};
    if (!cached)
        output.segments.reserve(tail->depth());
    // The pinned tail owns the complete parent chain for this synchronous walk.
    for (auto* node = tail.get(); node; node = node->parent().get()) {
        output.segments.push_back(node->segment());
        if (cached) {
            auto parent = node->parent();
            if (parent && cached->matches(parent)) {
                output.matched = true;
                break;
            }
        }
    }
    std::ranges::reverse(output.segments);
    return output;
}
inline std::vector<ir::MessageBatch> left_segments(ir::FrozenLeftRef tail) {
    return left_extension(transfer::move(tail), nullptr).segments;
}
}
