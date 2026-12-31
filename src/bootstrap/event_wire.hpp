#pragma once
#include <pal_native/prompt_ir.hpp>
namespace pal::native_v1::bootstrap::sidecar_host {
// The claim comes from the admitted descriptor, never from a packet.
enum class EventWire { none, origin, notice, workflow };
inline EventWire event_wire(ir::Json const* contract) noexcept {
  auto field = contract->find("post_events");
  if(field == contract->end()) return EventWire::none;
  if(*field == "origin.v1") return EventWire::origin;
  if(*field == "notice.v1") return EventWire::notice;
  if(*field == "notice.v2") return EventWire::workflow;
  return EventWire::none;
}
inline bool trusted_notice(EventWire wire) noexcept { return wire == EventWire::notice || wire == EventWire::workflow; }
}
