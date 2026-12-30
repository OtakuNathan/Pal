#pragma once
#include "pal_native/prompt_ir.hpp"
#include <optional>
#include <array>
#include "pal_native/replay_policy_values.hpp"

namespace pal::native_v1::model {
struct BindingEconomics {
    bool gateway = false;
    std::uint64_t minimum = 0, threshold = 0;
    double read = 0, anchor = 0, frontier = 0;
    std::string generation;
};
struct BindingMarker {
    bool gateway = false;
    std::uint64_t limit = 0;
};
struct BindingRoutePolicy {
    std::string counter, compact = "semantic_checkpoint";
    std::uint64_t physical_window = 0, max_input = 0, standard_input = 0;
    bool compact_with_tools = false;
};
// Value-only result from the selected strategy image. No image-owned code escapes.
struct BindingStrategyPlan {
    bool valid = false;
    std::string diagnostic{};
    std::string mode{}, dialect{}, profile_id{}, strategy{}, affinity{}, affinity_profile{};
    std::optional<BindingMarker> marker{};
    std::optional<BindingEconomics> economic{};
    BindingRoutePolicy route{};
    SwitchTable switches{};
};
// The cold compiler receives only persisted configuration facts.
struct ColdBindingRequest {
    std::string replay_origin;
    std::vector<std::string> levels;
    bool vision = false, secrets_available = false;
    std::uint64_t default_recovery_attempts = 3;
};
struct BindingPolicyQuery {
    std::string provider, model, shape, url;
    ir::Json capabilities;
    std::uint64_t minimum = 1024, threshold = 1024;
    std::string auth = "api_key_ref", transport = "http";
    std::uint64_t context_window = 0;
    // Cold strict route policy: image owns the capability validation.
    bool strict_endpoint = false;
    std::string credential_ref;
    std::optional<ColdBindingRequest> cold{};
    std::optional<BindingStrategyPlan> strategy_plan{};
};
// Data-only cold plan from the actual selected image. It never contains
// resolved secrets or a provider submission permit.
struct BindingColdPolicy {
    std::string base_url{}, access_profile{}, replay_family{};
    ir::Json mount_options = ir::Json::object();
    replay::HistoryAdmission history{};
    std::array<bool, 5> instructions{};
    std::optional<ir::ReasoningContext> reasoning_context{};
    // The selected assembly can offer a physical paid-cache carrier.
    // This is capability, not proof of a paid anchor or permission to renew.
    bool paid_carrier_capture = false;
    bool cache_turn_plan = false;
    bool recovery_enabled = false;
    std::uint64_t recovery_upper = 0, recovery_attempts = 0;
};
struct BindingPolicy : BindingStrategyPlan {
    ir::Json wire_options = ir::Json::object();
    std::optional<BindingColdPolicy> cold{};
};
}
