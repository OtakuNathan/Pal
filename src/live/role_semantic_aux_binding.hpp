#pragma once
#include "../model/role_semantic_auxiliary.hpp"
namespace portal::pal_live {
namespace role_semantic_aux = ::pal::native_v1::model::role_semantic_aux;
class RoleSemanticAuxiliary {
    role_semantic_aux::Owner owner_;

  public:
    RoleSemanticAuxiliary(unsigned version, unsigned operation, std::string endpoint,
                          std::string model, std::string shape)
        : owner_(version, operation, std::move(endpoint), std::move(model), std::move(shape)) {}
    role_semantic_aux::Receipt observe(role_semantic_aux::Frame value) {
        return owner_.observe(std::move(value));
    }
    role_semantic_aux::Receipt finish() {
        return owner_.finish();
    }
};
}
