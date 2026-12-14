#pragma once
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
            if (auto* error = std::get_if<Failure>(&digest))
                return std::move(*error);
            system_value = std::move(std::get<0>(digest));
        }
        return wire_parent_root(
            ir::Json::array({std::move(model), std::move(system_value), std::move(tools)}));
    }
};
}
