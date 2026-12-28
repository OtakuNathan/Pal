#pragma once
#include "pal_native/memory_checkpoint_metadata.hpp"
#include "values.hpp"
#include "pal_native/drain.hpp"
#include <algorithm>

namespace pal::native_v1::persistence::memory_metadata {
// Schema writer for detached already-committed metadata. No state or
// publication decisions are made here.
inline Json make_payload(WriteQuery query) {
    std::sort(query.background_ids.begin(), query.background_ids.end());
    Json receipts = Json::object();
    for (auto row : transfer::Drain{std::exchange(query.receipts, {})}) {
        auto identity = row.op_id;
        Json entry = {{"op_id", std::exchange(row.op_id, {})},
                      {"status", std::exchange(row.status, {})},
                      {"epoch_before", row.epoch_before},
                      {"epoch_after", row.epoch_after},
                      {"summary_source_id", std::exchange(row.summary_source_id, {})},
                      {"source_stamp", std::exchange(row.source_stamp, {})},
                      {"successor_turn_id", std::exchange(row.successor_turn_id, {})},
                      {"successor_revision", row.successor_revision},
                      {"removed_turn_ids", std::exchange(row.removed_turn_ids, {})},
                      {"removed_result_refs", std::exchange(row.removed_result_refs, {})},
                      {"cleanup_status", std::exchange(row.cleanup_status, {})},
                      {"created_at", std::exchange(row.created_at, {})}};
        receipts[identity].swap(entry);
    }
    auto root = [](std::optional<HistoryRootRecord> history) -> Json {
        if (!history)
            return nullptr;
        auto state = *transfer::move(history);
        Json abandoned = state.abandoned ? Json{{"run_id", state.abandoned->run_id},
                                                {"phase", state.abandoned->phase}}
                                         : Json(nullptr);
        return {{"incarnation", std::exchange(state.incarnation, {})},
                {"left_generation", state.left_generation},
                {"cut",
                 {{"turn_count", state.turn_count},
                  {"intra_messages", state.intra_messages},
                  {"revision", state.revision},
                  {"cut_id", std::exchange(state.cut_id, {})}}},
                {"abandoned_run", transfer::move(abandoned)}};
    }(std::exchange(query.history_root, {}));
    return {{"context_epoch", query.context_epoch},
            {"background_handoff_ids", std::exchange(query.background_ids, {})},
            {"compaction_receipts", transfer::move(receipts)},
            {"history_root", transfer::move(root)}};
}
// The packed shell and typed metadata cannot both claim these fields.
inline bool attach_payload(Json* shell, WriteQuery query) {
    auto* memory = memory_payload(shell);
    if (!memory || memory->contains("context_epoch") ||
        memory->contains("background_handoff_ids") || memory->contains("compaction_receipts") ||
        memory->contains("history_root"))
        return false;
    auto values = make_payload(transfer::move(query));
    for (auto it = values.begin(); it != values.end(); ++it)
        memory->emplace(it.key(), std::exchange(it.value(), {}));
    return true;
}
}
