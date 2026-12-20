#pragma once
#include "../persistence/format.hpp"
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace pal::native_v1::channel {
struct UserRoute {
    std::string endpoint, channel, reply_target = "{}", scope;
    std::optional<std::string> correlation;
    bool operator==(UserRoute const&) const = default;
};
// Turn-local defaults. Never persisted alongside the last human route.
struct TaskDestinations {
    std::vector<UserRoute> routes;
};
using UserRouteReceipt = persistence::Outcome<std::optional<UserRoute>>;

// The owner accepts exact local routing metadata, not a model request or
// delivery authority. Provider JSON is stored as an opaque lexical value.
class UserRouteOwner final {
    std::string root_;
    const std::thread::id owner_ = std::this_thread::get_id();
    std::optional<UserRoute> current_;
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }

  public:
    explicit UserRouteOwner(std::string root) : root_(std::move(root)) {}
    UserRouteOwner(UserRouteOwner const&) = delete;
    UserRouteOwner& operator=(UserRouteOwner const&) = delete;
    [[nodiscard]] UserRouteReceipt read();
    [[nodiscard]] UserRouteReceipt save(UserRoute value);
};
}
