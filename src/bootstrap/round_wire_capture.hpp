#pragma once
#include "../model/shapes/closed_wire_checkpoint.hpp"
#include "../persistence/lane.hpp"

namespace pal::native_v1::bootstrap::round_wire {
namespace wire = model::shapes::closed_wire;
namespace p = persistence;

// Owned by the FF task. No borrowed IR, callback, shape or append authority
// crosses this boundary. Materialize the journal envelope on the storage lane.
struct Delta {
    wire::Binding binding;
    std::string cut;
    ir::Json prior;
    http::UploadChunk pin;
    std::vector<std::size_t> ends;
    ir::Json satellite;

    [[nodiscard]] p::Outcome<p::Bytes> pack() noexcept {
        if (!prior.is_array())
            return {{p::Code::invalid}};
        std::string parent;
        if (!prior.empty()) {
            auto const* key = &prior.back();
            if (!key->is_array() || key->size() != 2 || !key->front().is_string())
                return {{p::Code::invalid}};
            parent.assign(key->front().get<std::string>());
        }
        auto saved = wire::capture(&binding, cut, transfer::move(parent), prior.size(),
                                   std::exchange(pin, {}), std::exchange(ends, {}),
                                   std::exchange(satellite, {}));
        if (!std::holds_alternative<ir::Json>(saved))
            return {{p::Code::invalid}};
        auto keys = prior;
        keys.push_back(ir::Json::array({cut, 1u}));
        auto changed = ir::Json::array();
        changed.push_back(
            {{"turn_id", cut},
             {"messages", ir::Json::array({std::get<ir::Json>(transfer::move(saved))})}});
        return p::encode_value({{"table", 1u},
                                {"prior_table", prior.empty() ? 0u : 1u},
                                {"prior", std::exchange(prior, {})},
                                {"keys", transfer::move(keys)},
                                {"changed", transfer::move(changed)}});
    }
};
}
