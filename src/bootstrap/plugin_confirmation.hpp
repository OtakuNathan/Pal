#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../control/pending_control.hpp"
#include "plugin_control.hpp"
#include <utility>

namespace pal::native_v1::bootstrap {
// Detached payload only. The generated pending-control relation owns
// admission, expiry and retirement. Never retain a plugin callback here.
class PluginConfirmation final {
    struct Draft {
        std::uint64_t scope, token;
        std::string id;
        PluginPreparedAction action;
    };
    control::PendingControls pending_;
    std::optional<Draft> draft_;
    static control::PendingKey key(std::uint64_t scope) {
        return {std::to_string(scope), "plugin_action"};
    }

  public:
    PluginConfirmation() = default;
    PluginConfirmation(PluginConfirmation const&) = delete;
    PluginConfirmation& operator=(PluginConfirmation const&) = delete;
    [[nodiscard]] bool active() const noexcept {
        return draft_.has_value();
    }
    [[nodiscard]] bool publish(std::uint64_t scope, std::string id, std::uint64_t now,
                               PluginPreparedAction action) {
        if (!scope || id.empty() || draft_ || !now || now + 60000 <= now)
            return false;
        auto receipt =
            pending_.publish({key(scope), id, now + 60000, true, control::PendingStage::waiting});
        if (receipt.code != control::PendingCode::ok || receipt.retired || !receipt.token ||
            receipt.stage != control::PendingStage::waiting)
            return false;
        draft_.emplace(Draft{scope, receipt.token, transfer::move(id), transfer::move(action)});
        return true;
    }
    [[nodiscard]] bool discard() {
        if (!draft_)
            return true;
        auto retired = pending_.transition(
            {key(draft_->scope), draft_->id, draft_->token, control::PendingEvent::remove, 0});
        if (retired.code != control::PendingCode::ok || retired.retired != draft_->token ||
            retired.stage != control::PendingStage::absent)
            return false;
        draft_.reset();
        return true;
    }
    using Result = std::variant<control::PendingCode, ConfirmedPluginAction>;
    [[nodiscard]] Result consume(std::uint64_t scope, std::string id, std::uint64_t now) {
        using Code = control::PendingCode;
        if (!draft_)
            return Code::missing;
        if (!now || scope != draft_->scope || id != draft_->id)
            return discard() ? Code::stale : Code::invalid;
        auto begun =
            pending_.transition({key(scope), id, draft_->token, control::PendingEvent::begin, now});
        if (begun.code != Code::ok || begun.stage != control::PendingStage::executing) {
            if (!discard() || begun.code == Code::ok)
                return Code::invalid;
            return begun.code;
        }
        auto action = std::exchange(draft_->action, {});
        if (!discard())
            return Code::invalid;
        return ConfirmedPluginAction{transfer::move(action)};
    }
};
}
