#pragma once
#include "hub_mount.hpp"
#include "local_endpoint.hpp"
#include "user_route.hpp"
namespace pal::native_v1::channel {
// Synchronous local provider. The shared Hub owns all publication transitions.
class PassiveEndpoint final {
  using Directory = HubDirectoryAccess;

public:
  PhysicalHubMount hub;
  bool manageable, loaded, accepts, detached;
  PassiveDevice device;
  explicit PassiveEndpoint(PassiveDeclaration declaration)
      : manageable(!declaration.installed_version.empty()), loaded(declaration.enabled), accepts(declaration.accepts), detached(declaration.detached),
        device(transfer::move(declaration).device) {}
  [[nodiscard]] std::optional<MountFailure> start(Directory* directory, std::string endpoint) {
    if(auto fault = hub.begin(directory, {transfer::move(endpoint), device.provider, device.kind, device.binding}, true)) return fault;
    if(!loaded || !accepts || detached) return hub.detach(directory, true);
    return hub.publish(directory, true);
  }
  [[nodiscard]] MessageAdmission accept_text(Directory::ro_type directory, std::string_view text) const noexcept {
    if(!hub.admitted(directory)) return MessageAdmission::unavailable;
    if(!accepts) return MessageAdmission::disabled;
    return device.accept(text);
  }
  [[nodiscard]] std::optional<UserRoute> destination(Directory::ro_type directory) const {
    if(!accepts || !hub.admitted(directory)) return {};
    auto endpoint = hub.endpoint();
    if(!endpoint) return {};
    return UserRoute{*transfer::move(endpoint), device.kind, device.reply_target, {}, {}};
  }
  [[nodiscard]] bool settled(Directory::ro_type directory) const noexcept {
    if(hub.admitted(directory)) return true;
    auto facts = hub.lifecycle(transfer::move(directory));
    return manageable && facts.code == HubCode::ok && !facts.ticket && facts.value.state == HubState::Detached && !facts.value.published &&
           !facts.value.transport;
  }
  [[nodiscard]] MountCloseReceipt close(Directory* directory) {
    hub.begin_close(directory, true);
    return hub.finish_close(directory, true, true);
  }
};
}
