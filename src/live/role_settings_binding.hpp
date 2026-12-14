#pragma once
#include "../model/role_data_lane.hpp"
namespace portal::pal_live {
namespace role_settings = ::pal::native_v1::model::role_settings;
class RoleSettings {
    using Lane = ::pal::native_v1::model::role_data::Lane;
    std::unique_ptr<Lane> lane_;

  public:
    RoleSettings(unsigned version, std::string path) {
        if (version == role_settings::contract_version)
            lane_ = std::make_unique<Lane>(std::move(path));
    }
    role_settings::Reply status() const {
        return {lane_ ? lane_->status() : role_settings::Status{role_settings::Code::unavailable}};
    }
    role_settings::Reply apply(role_settings::Command value) {
        return lane_ ? lane_->apply(std::move(value))
                     : role_settings::Reply{{role_settings::Code::unavailable}};
    }
    role_settings::EffortBatchReply resolve_efforts(role_settings::EffortBatch value) {
        return lane_ ? lane_->resolve_efforts(std::move(value))
                     : role_settings::EffortBatchReply{{role_settings::Code::unavailable}};
    }
    ::pal::native_v1::model::usage::Reply
    apply_usage(::pal::native_v1::model::usage::Command value) {
        return lane_ ? lane_->apply_usage(std::move(value))
                     : ::pal::native_v1::model::usage::Reply{
                           ::pal::native_v1::model::usage::Code::unavailable};
    }
    void close() {
        lane_.reset();
    }
};
}
