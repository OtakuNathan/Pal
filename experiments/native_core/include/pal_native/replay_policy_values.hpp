#pragma once
#include <memory>
#include <set>
#include <string>
#include <variant>
#include <compare>
#include <utility>

namespace pal::native_v1::model::replay {
struct Binding {
    std::string shape, endpoint, model;
    auto operator<=>(Binding const&) const = default;
};
struct Policy {
    Binding target;
    std::string origin;
    std::set<Binding> accepted;
    std::set<std::string, std::less<>> aliases, levels;
    bool updates = false;
};
// Immutable detached route facts; copies retain the same configuration, not history authority.
class PolicyPin {
    std::shared_ptr<const Policy> value_;

  public:
    explicit PolicyPin(Policy value) : value_(std::make_shared<const Policy>(std::move(value))) {}
    bool valid() const noexcept {
        return value_ && !value_->target.shape.empty() && !value_->target.endpoint.empty() &&
               !value_->target.model.empty() && !value_->origin.empty();
    }
    // Owner-local synchronous read. The pin remains alive for the entire check.
    Policy const& policy() const noexcept {
        return *value_;
    }
};
struct GuardUse {
    PolicyPin pin;
    bool check_route, check_payload;
};
// Empty legacy string means no check. A typed mode always has a policy pin.
using GuardRequest = std::variant<std::string, GuardUse>;
}
