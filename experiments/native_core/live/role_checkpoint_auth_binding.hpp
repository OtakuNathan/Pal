#pragma once
#include "../history/role_checkpoint_auth.hpp"
#include "../history/role_checkpoint_file.hpp"
namespace portal::pal_live {
class RoleCheckpointAuthentication {
  const bool valid_;

public:
  explicit RoleCheckpointAuthentication(unsigned version) : valid_(version == ::pal::native_v1::history::role_checkpoint_auth::contract_version) {}
  ::pal::native_v1::history::role_checkpoint_file::InventoryReceipt inventory_current(std::string root) const {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if(!valid_) return {{f::Code::invalid_version}, {}};
    return f::inventory(std::move(root));
  }
  ::pal::native_v1::history::role_checkpoint_file::Receipt retire_current(std::string root, std::string session) const {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if(!valid_) return {f::Code::invalid_version};
    return f::retire(std::move(root), std::move(session));
  }
  ::pal::native_v1::history::role_checkpoint_file::Receipt read_current(std::string root, std::string session) const {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if(!valid_) return {f::Code::invalid_version};
    return f::read(std::move(root), std::move(session));
  }
  ::pal::native_v1::history::role_checkpoint_file::Receipt publish_current(std::string root, std::string session, std::string raw) const {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if(!valid_) return {f::Code::invalid_version};
    return f::publish(std::move(root), std::move(session), std::move(raw));
  }
  ::pal::native_v1::history::role_checkpoint_auth::SealReceipt seal(std::string root, std::string raw) const {
    namespace a = ::pal::native_v1::history::role_checkpoint_auth;
    if(!valid_) {
      ::pal::native_v1::security::fernet::Cleansed rejected(std::move(raw));
      return {a::Code::invalid_version};
    }
    return a::seal(std::move(root), std::move(raw));
  }
  ::pal::native_v1::history::role_checkpoint_auth::Receipt admit_public(std::string envelope) const {
    namespace a = ::pal::native_v1::history::role_checkpoint_auth;
    if(!valid_) return {a::Code::invalid_version};
    auto admitted = a::decode_envelope(envelope);
    if(auto* failure = std::get_if<a::Receipt>(&admitted)) return std::move(*failure);
    // Header admission is strictly keyless and never releases plaintext.
    return {a::Code::ok};
  }
  ::pal::native_v1::history::role_checkpoint_auth::Receipt authenticate(std::string root, std::string envelope) const {
    namespace a = ::pal::native_v1::history::role_checkpoint_auth;
    if(!valid_) return {a::Code::invalid_version};
    return a::authenticate(std::move(root), std::move(envelope));
  }
};
}
