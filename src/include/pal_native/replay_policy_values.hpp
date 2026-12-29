#pragma once
#include "host_pin.hpp"
#include "switch_advice.hpp"
#include <vector>
#include <memory>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <compare>
#include <utility>

namespace pal::native_v1::model::replay {
struct Binding {
    std::string shape, endpoint, model;
    friend auto operator<=>(Binding, Binding) = default;
};
struct CatalogBinding {
    std::uint64_t owner, generation;
    std::string endpoint, digest;
};
// Bound image/shape capabilities, not request-owned metadata. The native
// history owner applies these to its sealed semantic facts.
struct HistoryAdmission {
    bool vision, scoped, effort, unbound_reasoning, private_recovery;
    bool root_instructions, manual_budget, reasoning_context;
};
struct ReplayEdge {
    Binding source;
    std::string origin;
    bool history = false, reasoning = false, compaction = false, native_source = false,
         cold_cache = false;
};
struct Policy {
    Binding target;
    std::string origin;
    std::set<Binding> accepted;
    std::set<std::string, std::less<>> aliases, levels;
    bool updates = false;
    std::optional<CatalogBinding> catalog{};
    std::optional<HistoryAdmission> history{};
    SwitchTable switches{};
    std::vector<ReplayEdge> edges{};
    [[nodiscard]] ReplayEdge const* edge(std::string_view endpoint) const noexcept {
        for (auto it = edges.cbegin(); it != edges.cend(); ++it)
            if (it->source.endpoint == endpoint)
                return &*it;
        return nullptr;
    }
};
// Immutable detached route facts; copies retain the same configuration, not history authority.
class PolicyPin {
    flux_foundry::lite_ptr<const Policy> value_;

  public:
    explicit PolicyPin(Policy value)
        : value_(flux_foundry::make_lite_ptr<const Policy>(transfer::move(value))) {}
    bool valid() const noexcept {
        return value_ && !value_->target.shape.empty() && !value_->target.endpoint.empty() &&
               !value_->target.model.empty() && !value_->origin.empty();
    }
    // Owner-local synchronous read. The pin remains alive for the entire check.
    Policy const* policy() const noexcept {
        return value_.get();
    }
};
struct GuardUse {
    PolicyPin pin;
    bool check_route, check_payload;
    std::optional<HistoryAdmission> history{};
};
// Empty legacy string means no check. A typed mode always has a policy pin.
using GuardRequest = std::variant<std::string, GuardUse>;
}
