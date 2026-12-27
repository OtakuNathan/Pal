#pragma once
#include "../history/role_checkpoint_replay.hpp"
namespace portal::pal_live {
namespace role_checkpoint_replay = ::pal::native_v1::history::role_checkpoint_replay;
class RoleCheckpointReplay {
    bool valid_;

  public:
    explicit RoleCheckpointReplay(unsigned version)
        : valid_(version == role_checkpoint_replay::contract_version) {}
    role_checkpoint_replay::Receipt observe(role_checkpoint_replay::Query value) const {
        if (!valid_)
            return {role_checkpoint_replay::Code::invalid_version};
        return role_checkpoint_replay::observe(std::move(value.root), std::move(value.session),
                                               std::move(value.attempt), std::move(value.digest),
                                               std::move(value.workflow), std::move(value.stage),
                                               value.fence);
    }
};
}
