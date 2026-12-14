#pragma once
#include "turn_table.hpp"
#include "pal_native/archive_reference.hpp"

namespace pal::native_v1::history {
struct FrozenArchiveRows {
    TableOutcome outcome;
    ir::Json rows;
};
inline FrozenArchiveRows project_frozen_archive_rows(FrozenSpanPin pin) {
    if (!pin.value)
        return {{TableCode::invalid, "compact archive source missing"}, {}};
    ArchiveProjection projection;
    for (auto const& turn : pin.value->turns) {
        if (!turn.header)
            return {{TableCode::invalid, "compact archive source header unavailable"}, {}};
        auto outcome = project_archive_turn(projection, turn.turn_id, turn.header->conversation,
                                            turn.messages);
        if (!outcome)
            return {outcome, {}};
    }
    auto finalized = projection.finalize();
    if (!finalized)
        return {finalized, {}};
    return {{}, std::move(projection.rows)};
}
inline TableRead read_frozen_archive(FrozenSpanPin pin) {
    auto projected = project_frozen_archive_rows(std::move(pin));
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
    auto projected = project_frozen_archive_rows(std::move(pin));
    if (!projected.outcome)
        return {projected.outcome, false, {}, {}};
    using Code = persistence::archive_reference::Code;
    auto prepared =
        persistence::archive_reference::prepare(std::move(request), std::move(projected.rows));
    switch (prepared.code) {
    case Code::ok:
        return {{}, false, std::move(prepared.header), std::move(prepared.batch)};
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
