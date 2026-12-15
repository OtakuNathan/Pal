#pragma once
#include "../history/role_checkpoint_auth.hpp"
#include "../history/role_checkpoint_file.hpp"
namespace portal::pal_live {
class RoleCheckpointAuthentication {
    const bool valid_;

  public:
    explicit RoleCheckpointAuthentication(unsigned version)
        : valid_(version == ::pal::native_v1::history::role_checkpoint_auth::contract_version) {}
    ::pal::native_v1::history::role_checkpoint_file::InventoryReceipt
    inventory_current(std::string root) const noexcept;
    ::pal::native_v1::history::role_checkpoint_file::Receipt
    retire_current(std::string root, std::string session) const noexcept;
    ::pal::native_v1::history::role_checkpoint_file::Receipt
    read_current(std::string root, std::string session) const noexcept;
    ::pal::native_v1::history::role_checkpoint_file::Receipt
    publish_current(std::string root, std::string session, std::string raw) const noexcept;
    ::pal::native_v1::history::role_checkpoint_auth::SealReceipt
    seal(std::string root, std::string raw) const noexcept;
    ::pal::native_v1::history::role_checkpoint_auth::Receipt
    admit_public(std::string envelope) const noexcept;
    ::pal::native_v1::history::role_checkpoint_auth::Receipt
    authenticate(std::string root, std::string envelope) const noexcept;
};
}
