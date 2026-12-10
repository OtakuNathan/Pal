#pragma once
#include "../history/role_checkpoint_auth.hpp"
namespace portal::pal_live {
class RoleCheckpointAuthentication {
  const bool valid_;

public:
  explicit RoleCheckpointAuthentication(unsigned version) : valid_(version == ::pal::native_v1::history::role_checkpoint_auth::contract_version) {}
  ::pal::native_v1::history::role_checkpoint_auth::Receipt authenticate(std::string root, std::string envelope) const {
    namespace a = ::pal::native_v1::history::role_checkpoint_auth;
    if(!valid_) return {a::Code::invalid_version};
    return a::authenticate(std::move(root), std::move(envelope));
  }
};
}
