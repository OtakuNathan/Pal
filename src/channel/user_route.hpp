#pragma once
#include "../persistence/format.hpp"
#include <optional>
#include <utility>
#include <string>
#include "../include/pal_native/thread_affinity.hpp"
#include "../include/pal_native/transfer.hpp"
#include <vector>

namespace pal::native_v1::channel {
struct UserRoute {
    std::string endpoint, channel, reply_target = "{}", scope;
    std::optional<std::string> correlation;
    friend bool operator==(UserRoute, UserRoute) = default;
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
    const ThreadAffinity owner_{};
    std::optional<UserRoute> current_;
    bool on_owner() const noexcept {
        return owner_.here();
    }

  public:
    explicit UserRouteOwner(std::string root) : root_(transfer::move(root)) {}
    UserRouteOwner(UserRouteOwner const&) = delete;
    UserRouteOwner& operator=(UserRouteOwner const&) = delete;
    [[nodiscard]] UserRouteReceipt read();
    [[nodiscard]] UserRouteReceipt save(UserRoute value);
};
}
