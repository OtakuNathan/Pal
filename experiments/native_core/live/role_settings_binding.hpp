#pragma once
#include "../model/role_settings.hpp"
#include "../detail/fixed_storage_lane.hpp"
namespace portal::pal_live {
namespace role_settings = ::pal::native_v1::model::role_settings;
class RoleSettings {
  using Lane = ::pal::native_v1::detail::FixedStorageLane<role_settings::Owner, role_settings::Command, role_settings::Reply, role_settings::Status,
                                                          role_settings::Code>;
  std::unique_ptr<Lane> lane_;

public:
  RoleSettings(unsigned version, std::string path) {
    if(version == role_settings::contract_version) lane_ = std::make_unique<Lane>(std::move(path));
  }
  role_settings::Reply status() const { return {lane_ ? lane_->status() : role_settings::Status{role_settings::Code::unavailable}}; }
  role_settings::Reply apply(role_settings::Command value) {
    return lane_ ? lane_->apply(std::move(value)) : role_settings::Reply{{role_settings::Code::unavailable}};
  }
  void close() { lane_.reset(); }
};
}
