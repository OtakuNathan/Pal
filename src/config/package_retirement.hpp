#pragma once
#include "package_removal.hpp"
#include "package_transaction.hpp"

namespace pal::native_v1::config::packages::removal {
using Error = std::optional<Failure>;
struct Transaction {
    publication::Fence fence;
    persistence::Descriptor base{}, community{}, installed{}, archive{};
    std::string root, source, id, job, retired{};
    ir::Json previous{}, record{};
    std::optional<std::string> retained{};
    bool changed_preference{}, intent_visible{};
    [[nodiscard]] Receipt perform(Ticket, std::optional<Failure>, std::stop_token);
    [[nodiscard]] Error retire();
    [[nodiscard]] Error save(std::string stage);
    [[nodiscard]] Error validate_ownership();
    [[nodiscard]] Error purge(std::stop_token);
    [[nodiscard]] Error cleanup(std::string relative);
};
using Opened = std::variant<ir::Json, Failure, InstallBusy, Transaction>;
[[nodiscard]] Opened open(std::string root, std::string source, job::Launch, std::stop_token);
}
