#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "turn_table.hpp"
#include "../persistence/values.hpp"

namespace pal::native_v1::history {
// Native cold recovery codec. The caller owns the private table and decides
// when its prepared ticket may publish. This synchronous borrow cannot
// escape; neither the persistence bytes nor the result retain the table.
inline TableColdSnapshotPrepared
prepare_packed_checkpoint(TurnTable* table, persistence::Bytes bytes, std::string repair_root) {
    auto decoded = persistence::decode_value<ir::Json>(transfer::move(bytes));
    if (!decoded.failure.ok())
        return {{{TableCode::syntax, "invalid packed cold history"}}, {}};
    return table->prepare_cold_snapshot_value(transfer::move(decoded).value,
                                              transfer::move(repair_root));
}
inline TableColdSnapshotPrepared prepare_detached_checkpoint_value(TurnTable* table,
                                                                   ir::Json records,
                                                                   std::string repair_root,
                                                                   ir::Json root) {
    auto payload = ir::Json::array();
    payload.push_back(transfer::move(records));
    payload.push_back(transfer::move(root));
    return table->prepare_cold_snapshot_value(transfer::move(payload), transfer::move(repair_root));
}
inline TableColdSnapshotPrepared prepare_detached_checkpoint_packed(TurnTable* table,
                                                                    persistence::Bytes records,
                                                                    std::string repair_root,
                                                                    persistence::Bytes root) {
    auto value = persistence::decode_value<ir::Json>(transfer::move(records));
    if (!value.failure.ok())
        return {{{TableCode::syntax, "invalid packed recovery records"}}, {}};
    ir::Json root_value = nullptr;
    if (!root.empty()) {
        auto decoded = persistence::decode_value<ir::Json>(transfer::move(root));
        if (!decoded.failure.ok() || decoded.value.is_null())
            return {{{TableCode::syntax, "invalid packed recovery root"}}, {}};
        wire_json::replace(&root_value, transfer::move(decoded).value);
    }
    return prepare_detached_checkpoint_value(table, transfer::move(value).value,
                                             transfer::move(repair_root),
                                             transfer::move(root_value));
}
inline cold_record::RecoveryReferences read_packed_recovery_references(persistence::Bytes bytes,
                                                                       bool exact_physical) {
    auto decoded = persistence::decode_value<ir::Json>(transfer::move(bytes));
    if (!decoded.failure.ok())
        return {{TableCode::syntax, "invalid packed recovery history"}};
    return cold_record::recovery_reference_receipt(transfer::move(decoded).value, exact_physical);
}
inline cold_record::RecoveryReferences read_packed_recovery_references(persistence::Bytes bytes) {
    return read_packed_recovery_references(transfer::move(bytes), false);
}

}
