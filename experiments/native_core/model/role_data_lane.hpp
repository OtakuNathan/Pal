#pragma once
#include "role_settings.hpp"
#include "usage_ledger.hpp"
#include "../detail/fixed_storage_lane.hpp"

namespace pal::native_v1::model::role_data {
inline constexpr unsigned usage_contract_version = 1;
using Command = std::variant<role_settings::Command, role_settings::EffortBatch, usage::Command>;
using Result = std::variant<role_settings::Reply, role_settings::EffortBatchReply, usage::Reply>;
struct Reply {
    role_settings::Status status{};
    Result result{};
};

// Both independent data domains live on the existing local role FF lane.
// Usage has no access to model transport or the shared database.
class Owner final {
    role_settings::Owner settings_;
    usage::Ledger usage_;

  public:
    role_settings::Status configure(std::string path) {
        return settings_.configure(std::move(path));
    }
    Reply apply(Command command) {
        if (auto* value = std::get_if<role_settings::Command>(&command))
            return {{}, settings_.apply(std::move(*value))};
        if (auto* value = std::get_if<role_settings::EffortBatch>(&command))
            return {{}, settings_.resolve_efforts(std::move(*value))};
        if (auto* value = std::get_if<usage::Command>(&command))
            return {{}, usage_.apply(std::move(*value))};
        return {{role_settings::Code::invalid}};
    }
};

class Lane final {
    using Storage =
        ::pal::native_v1::detail::FixedStorageLane<Owner, Command, Reply, role_settings::Status,
                                                   role_settings::Code>;
    Storage storage_;

  public:
    explicit Lane(std::string path) : storage_(std::move(path)) {}
    role_settings::Status status() const noexcept {
        return storage_.status();
    }
    role_settings::Reply apply(role_settings::Command command) noexcept {
        auto reply = storage_.apply(std::move(command));
        if (!reply.status.ok())
            return {reply.status};
        if (auto* result = std::get_if<role_settings::Reply>(&reply.result))
            return std::move(*result);
        return {{role_settings::Code::invalid}};
    }
    role_settings::EffortBatchReply resolve_efforts(role_settings::EffortBatch command) noexcept {
        auto reply = storage_.apply(std::move(command));
        if (!reply.status.ok())
            return {reply.status};
        if (auto* result = std::get_if<role_settings::EffortBatchReply>(&reply.result))
            return std::move(*result);
        return {{role_settings::Code::invalid}};
    }
    usage::Reply apply_usage(usage::Command command) noexcept {
        auto reply = storage_.apply(std::move(command));
        if (!reply.status.ok())
            return {reply.status.code == role_settings::Code::busy ? usage::Code::busy
                                                                   : usage::Code::unavailable};
        if (auto* result = std::get_if<usage::Reply>(&reply.result))
            return std::move(*result);
        return {usage::Code::invalid};
    }
};
}
