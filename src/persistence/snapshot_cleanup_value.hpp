#pragma once
#include "snapshot_cleanup_contract.hpp"
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::persistence::snapshot_retirement {
// The durable Execution payload itself is the authorization for this
// subtraction. Independently check the resident's proposed successor and
// every physical reference before performing the first filesystem effect.
struct Prepared {
    Json snapshots;
    std::vector<ir::SnapshotRef> retired;
};

inline Outcome<Prepared> prepare(Json durable, Plan plan) {
    auto command = transfer::move(plan).consume();
    auto source = decode_value(std::exchange(command.source, {}));
    if (!source.failure.ok())
        return {source.failure};
    if (source.value != durable)
        return {{Code::stale}};
    auto successor = decode_value(std::exchange(command.successor, {}));
    if (!successor.failure.ok())
        return {successor.failure};
    auto current = durable.find("result_snapshots");
    if (current == durable.end() || !current->is_object() || current->size() != 2 ||
        !current->contains("refs") || !current->contains("pending_retirements") ||
        !(*current)["refs"].is_array() || !(*current)["pending_retirements"].is_array() ||
        command.retired.empty())
        return {{Code::invalid}};
    std::set<std::string> pending;
    auto* retirements = &(*current)["pending_retirements"];
    for (auto id = retirements->cbegin(); id != retirements->cend(); ++id)
        if (!id->is_string() || !pending.insert(id->get<std::string>()).second)
            return {{Code::invalid}};
    if (pending.size() != command.retired.size())
        return {{Code::invalid}};
    Json retained = Json::array();
    std::set<std::string> seen;
    std::size_t retired_count{};
    auto* records = &(*current)["refs"];
    for (auto row = records->cbegin(); row != records->cend(); ++row) {
        auto decoded = ir::decode_snapshot_reference(ir::Json(*row));
        auto* ref = std::get_if<ir::SnapshotRef>(&decoded);
        if (!ref || !seen.insert(ref->snapshot_id).second)
            return {{Code::invalid}};
        if (!pending.contains(ref->snapshot_id)) {
            retained.push_back(*row);
            continue;
        }
        // The owner plan retains the authoritative ledger order.
        if (retired_count >= command.retired.size())
            return {{Code::invalid}};
        auto const* claimed = &command.retired[retired_count++];
        if (ref->snapshot_id != claimed->snapshot_id || ref->path != claimed->path ||
            ref->digest != claimed->digest || ref->size_bytes != claimed->size_bytes ||
            ref->origin_call_id != claimed->origin_call_id || ref->coverage != claimed->coverage)
            return {{Code::invalid}};
    }
    if (retired_count != pending.size())
        return {{Code::invalid}};
    Json next{{"refs", transfer::move(retained)}};
    current->swap(next);
    if (durable != successor.value)
        return {{Code::invalid}};
    return {{}, {std::exchange(*current, {}), transfer::move(command).retired}};
}
}
