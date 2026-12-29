#pragma once
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "wire_lineage.hpp"

namespace pal::native_v1::model::shapes {
struct InteractionLineage : WireInputLineage {
    CacheDigest system;
    bool system_seen = false;
    bool initialize() noexcept {
        return WireInputLineage::initialize() && system.initialize();
    }
    ShapeStatus append_system(std::string_view text) {
        if ((system_seen && !system.append("\n\n")) || !system.append(text))
            return cache_digest_refused();
        system_seen = true;
        return {};
    }
    ShapeResult<std::string> root_digest(std::string model, ir::Json tools) const {
        ir::Json system_value;
        if (system_seen) {
            auto digest = system.hex();
            if (std::holds_alternative<Failure>(digest))
                return std::get<Failure>(transfer::move(digest));
            wire_json::replace(&system_value, std::get<0>(transfer::move(digest)));
        }
        return WireParentRoot{ir::Json::array({transfer::move(model), transfer::move(system_value),
                                               transfer::move(tools)})}
            .digest();
    }
};
}
