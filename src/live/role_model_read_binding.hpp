#pragma once
#include "../model/role_model_read.hpp"
namespace portal::pal_live {
namespace role_model_read = ::pal::native_v1::model::role_read;
class RoleModelRead {
    role_model_read::Owner owner_;

  public:
    RoleModelRead(unsigned version, std::string path) : owner_(version, std::move(path)) {}
    ::pal::native_v1::model::settings::Reply status() const {
        return owner_.status();
    }
    role_model_read::Capture capture() const {
        return owner_.capture();
    }
    role_model_read::Capture observe_endpoint(std::string identity, bool aliases,
                                              bool active) const {
        return owner_.observe_endpoint(std::move(identity), aliases, active);
    }
    ::pal::native_v1::model::endpoints::Inventory catalog(bool enabled_only) const {
        return owner_.catalog(enabled_only);
    }
    ::pal::native_v1::model::settings::Reply setting(std::string key) const {
        return owner_.setting(std::move(key));
    }
};
}
