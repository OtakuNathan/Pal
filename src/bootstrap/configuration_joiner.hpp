#pragma once
#include "dialogue_session.hpp"
#include "pal_native/transfer.hpp"

namespace pal::native_v1::bootstrap {
// The human and side joins both lend the configuration port only for
// the synchronous join. No adapter can acquire its own second root here.
class ConfigurationJoiner final {
    lease::access::exclusive_access<DialogueJoiner> target_;
    ConfigurationAccess configuration_;

  public:
    ConfigurationJoiner(DialogueJoiner* target, ConfigurationPort* owner)
        : target_(lease::access::make_rw(*target)), configuration_(lease::access::make_rw(*owner)) {
    }
    ResidentSlot<DialogueJoiner, ConfigurationJoiner> port{this};
    int wait_identity(int fd) {
        return target_->wait_identity(fd);
    }
    std::optional<DialogueStep> join(DialogueOwner* owner, DialogueStep step, JoinScope scope) {
        if (scope.configuration)
            return {};
        return target_->join(owner, transfer::move(step),
                             JoinScope{&configuration_, transfer::move(scope).source});
    }
    std::optional<DialogueStep> finish_side(DialogueOwner* owner, DialogueStep step) {
        return target_->join(owner, transfer::move(step),
                             JoinScope{&configuration_, SideReceipt{}});
    }
};
}
