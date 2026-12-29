#include <pal_native/json_write.hpp>
#include "pal_native/model_assembly.hpp"
#include <limits>
namespace pal::native_v1::model {
namespace {
struct Fixture final {
    static CacheLifetime describe_cache(CacheLifetimeQuery value) noexcept {
        // Private short lifetime for the real due-time heartbeat fixture.
        const bool hot_compact = value.reminder_ttl == 11;
        auto ttl = value.reminder_ttl == 10 || hot_compact ? std::uint64_t(10) : std::uint64_t(77);
        return {ttl, CacheLifetimeSource::model,
                keepalive::Terms{.125, hot_compact ? .5 : 2., 3., 1.5, ttl, 4}};
    }
    static BindingPolicy describe_binding(BindingPolicyQuery query) noexcept {
        BindingPolicy result;
        result.valid = true;
        result.mode.assign("disabled");
        result.dialect.assign("none");
        result.affinity.assign("none");
        wire_json::put(&result.wire_options, "send_temperature", false);
        wire_json::put(&result.wire_options, "instructions", false);
        result.route.physical_window = 777000;
        result.route.max_input = 700000;
        result.route.standard_input = 1000;
        auto choice = query.capabilities.find("fixture_policy_case");
        if (choice != query.capabilities.end() && choice->is_string()) {
            auto mode = choice->get<std::string_view>();
            if (mode == "allowed_duplicate")
                wire_json::put(&result.wire_options, "effort_allowed_levels",
                               ir::Json::array({"low", "low"}));
            if (mode == "allowed_empty")
                wire_json::put(&result.wire_options, "effort_allowed_levels", ir::Json::array());
            if (mode == "transition_missing")
                wire_json::put(&result.wire_options, "effort_updates", true);
            if (mode == "transition_outside") {
                wire_json::put(&result.wire_options, "effort_updates", true);
                wire_json::put(&result.wire_options, "effort_allowed_levels",
                               ir::Json::array({"low", "high"}));
                wire_json::put(&result.wire_options, "effort_append_from",
                               {{"high", ir::Json::array({"max"})}});
            }
            if (mode == "route")
                result.route.counter.assign("anthropic_messages");
            if (mode == "mode")
                result.mode.assign("mystery");
            if (mode == "wire_nonfinite")
                wire_json::put(&result.wire_options, "fixture",
                               std::numeric_limits<double>::quiet_NaN());
            if (mode == "wire_utf8")
                wire_json::put(&result.wire_options, "fixture",
                               std::string(1, static_cast<char>(0xff)));
            if (mode == "valid") {
                wire_json::put(&result.wire_options, "effort_updates", true);
                wire_json::put(&result.wire_options, "effort_allowed_levels",
                               ir::Json::array({"high", "low"}));
                wire_json::put(&result.wire_options, "effort_append_from",
                               {{"high", ir::Json::array({"low", "high"})}});
            }
        }
        if (query.cold) {
            // Deliberately image-owned descriptor, not guessed from the shape.
            BindingColdPolicy cold;
            cold.base_url.assign(query.url);
            cold.history.vision = query.cold->vision;
            cold.history.reasoning_context = true;
            cold.recovery_enabled = true;
            cold.recovery_upper = 8192;
            cold.recovery_attempts = 2;
            result.cold.emplace(transfer::move(cold));
        }
        return result;
    }
    static ServiceBinding bind(EndpointConfig config, IoPorts io, ShapeFactory shape,
                               StrategyAccess strategy) noexcept {
        if (!shape)
            return {{RegistryCode::bind_refused}};
        config.strategy.emplace(transfer::move(strategy));
        return transfer::move(shape).bind(transfer::move(config), transfer::move(io));
    }
};

}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const*
pal_model_assembly_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr ModelAssemblyV1 descriptor{module_abi,
                                                sizeof(ModelAssemblyV1),
                                                "fixture_cache_assembly",
                                                Fixture::bind,
                                                Fixture::describe_cache,
                                                Fixture::describe_binding,
                                                key_or_local_selection};
    return &descriptor;
}
