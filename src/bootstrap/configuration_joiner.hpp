#pragma once
#include "dialogue_session.hpp"
#include "pal_native/transfer.hpp"

namespace pal::native_v1::bootstrap {
// The human and side joins both lend the configuration port only for
// the synchronous join. No adapter can acquire its own second root here.
class ConfigurationJoiner final : public DialogueJoiner {
    lease::access::exclusive_access<DialogueJoiner> target_;
    ConfigurationAccess configuration_;

  public:
    ConfigurationJoiner(DialogueJoiner* target, ConfigurationPort* owner)
        : target_(lease::access::make_rw(*target)), configuration_(lease::access::make_rw(*owner)) {
    }
    int wait_identity(int fd) override {
        return target_->wait_identity(fd);
    }
    std::optional<DialogueStep> finish(DialogueOwner* owner, DialogueStep step) override {
        return target_->finish_with_configuration(owner, transfer::move(step), &configuration_);
    }
    std::optional<DialogueStep> finish_text(DialogueOwner* owner, DialogueStep step,
                                            HumanSideIngress* ingress) override {
        return target_->finish_text_with_configuration(owner, transfer::move(step), ingress,
                                                       &configuration_);
    }
    std::optional<DialogueStep> finish_side(DialogueOwner* owner, DialogueStep step) {
        return target_->finish_side_with_configuration(owner, transfer::move(step),
                                                       &configuration_);
    }
};
}
