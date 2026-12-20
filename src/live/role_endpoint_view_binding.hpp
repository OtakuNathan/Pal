#pragma once
#include "../model/role_endpoint_view.hpp"
namespace portal::pal_live {
namespace role_endpoint_view = ::pal::native_v1::model::role_endpoint_view;
class RoleEndpointView {
    role_endpoint_view::Owner owner_;

  public:
    RoleEndpointView(unsigned version, role_endpoint_view::Rows rows)
        : owner_(version, std::move(rows)) {}
    unsigned status() const {
        return static_cast<unsigned>(owner_.status());
    }
    role_endpoint_view::Route lookup(std::string identity, bool vision) const {
        return owner_.lookup(std::move(identity), vision);
    }
    role_endpoint_view::Budget output(role_endpoint_view::Query query) const {
        return owner_.output(std::move(query));
    }
};
}
