#pragma once
#include "../model/role_semantic_receipt.hpp"
namespace portal::pal_live {
namespace role_semantic = ::pal::native_v1::model::role_semantic;
class RoleSemanticReceipt {
    role_semantic::Owner owner_;

  public:
    RoleSemanticReceipt(unsigned version, std::string request)
        : owner_(version, std::move(request)) {}
    role_semantic::Receipt observe(role_semantic::Frame value) {
        return owner_.observe(std::move(value));
    }
    role_semantic::Receipt finish(role_semantic::Identities value) {
        return owner_.finish(std::move(value));
    }
};
}
