#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "turn_table.hpp"
#include "pal_native/archive_reference.hpp"

namespace pal::native_v1::history {
struct FrozenArchiveRows {
    TableOutcome outcome;
    ir::Json rows;
};
struct FrozenArchiveProjector {
    ArchiveProjection projection;
    FrozenArchiveRows project(FrozenSpanPin pin) {
        if (!pin.value)
            return {{TableCode::invalid, "compact archive source missing"}, {}};
        for (auto turn = pin.value->turns.cbegin(); turn != pin.value->turns.cend(); ++turn) {
            if (!turn->header)
                return {{TableCode::invalid, "compact archive source header unavailable"}, {}};
            auto outcome = project_archive_turn(&projection, &turn->turn_id,
                                                &turn->header->conversation, &turn->messages);
            if (!outcome)
                return {outcome, {}};
        }
        auto finalized = projection.finalize();
        if (!finalized)
            return {finalized, {}};
        return {{}, std::exchange(projection.rows, {})};
    }
};
inline FrozenArchiveRows project_frozen_archive_rows(FrozenSpanPin pin) {
    return FrozenArchiveProjector{}.project(transfer::move(pin));
}
inline TableRead read_frozen_archive(FrozenSpanPin pin) {
    auto projected = project_frozen_archive_rows(transfer::move(pin));
    if (!projected.outcome)
        return {projected.outcome, {}};
    return {{}, projected.rows.dump()};
}
struct FrozenArchiveReference {
    TableOutcome outcome;
    bool legacy{};
    std::string header;
    std::optional<persistence::archive_outbox::PreparedBatch> batch;
};
inline FrozenArchiveReference
prepare_frozen_archive(FrozenSpanPin pin, persistence::archive_reference::Request request) {
    if (!pin.value || request.stamp != pin.stamp)
        return {{TableCode::stale, "archive source stamp changed"}, false, {}, {}};
    auto projected = project_frozen_archive_rows(transfer::move(pin));
    if (!projected.outcome)
        return {projected.outcome, false, {}, {}};
    using Code = persistence::archive_reference::Code;
    auto prepared = persistence::archive_reference::prepare(transfer::move(request),
                                                            transfer::move(projected).rows);
    switch (prepared.code) {
    case Code::ok:
        return {{}, false, std::exchange(prepared.header, {}), std::exchange(prepared.batch, {})};
    case Code::legacy_comparison:
        return {{}, true, {}, {}};
    case Code::invalid_zone:
        return {{TableCode::schema, "invalid archive reference timezone"}, false, {}, {}};
    case Code::calendar_range:
        return {{TableCode::schema, "archive reference calendar range refused"}, false, {}, {}};
    case Code::limit:
        return {{TableCode::limit, "archive reference exceeds transfer bound"}, false, {}, {}};
    default:
        return {{TableCode::schema, "invalid archive reference"}, false, {}, {}};
    }
}
}
