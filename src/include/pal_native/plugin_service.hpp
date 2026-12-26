#pragma once
#include "transfer.hpp"
#include <portal/rpc/typed.h>
#include <cstdint>
#include <functional>
#include <variant>
#include <utility>
#include <string>

namespace pal::native_v1::plugin_service {
struct Description {
  std::uint64_t attachment{};
  std::string provider, direct;
};
struct IdleReceipt {
  std::uint64_t attachment{}, ticket{};
  bool busy = true;
};
}
#define PAL_DESCRIPTION_FIELDS(X, T)                                                                                                                           \
  X(T, 1, attachment, portal::wire::u64)                                                                                                                       \
  X(T, 2, provider, portal::wire::blob<256>)                                                                                                                   \
  X(T, 3, direct, portal::wire::blob<1048576>)
#define PAL_IDLE_FIELDS(X, T)                                                                                                                                  \
  X(T, 1, attachment, portal::wire::u64)                                                                                                                       \
  X(T, 2, ticket, portal::wire::u64)                                                                                                                           \
  X(T, 3, busy, portal::wire::boolean)
PORTAL_WIRE_RECORD(pal::native_v1::plugin_service::Description, 0x504c0201, 1, PAL_DESCRIPTION_FIELDS);
PORTAL_WIRE_RECORD(pal::native_v1::plugin_service::IdleReceipt, 0x504c0202, 1, PAL_IDLE_FIELDS);
#undef PAL_IDLE_FIELDS
#undef PAL_DESCRIPTION_FIELDS
namespace pal::native_v1::plugin_service {
namespace w = portal::wire;
#define PAL_PLUGIN_RPC(name, id, rev, ...) using name = portal::typed_rpc::method<id, rev, __VA_ARGS__>;
#include "plugin_service.def"
#undef PAL_PLUGIN_RPC

// A failed probe must never authorize retirement. A lost transport yields
// no receipt and requires explicit rejection by the lifecycle owner.
using Endpoint = std::variant<portal::typed_rpc::router, w::errc>;
[[nodiscard]] inline Endpoint bind_control(Description identity, std::function<bool()> busy) {
  if(!identity.attachment || identity.provider.empty() || identity.provider.size() > 256 || identity.direct.empty() || identity.direct.size() > 1048576 ||
     !busy)
    return w::errc::invalid_value;
  const auto attachment = identity.attachment;
  portal::typed_rpc::router server;
  auto result = server.define<Describe>([value = transfer::move(identity)]() { return value; });
  if(result != w::errc::ok) return result;
  result = server.define<ProbeIdle>(
      [attachment, probe = transfer::move(busy)](std::uint64_t ticket) { return IdleReceipt{attachment, ticket, !ticket || probe()}; });
  if(result != w::errc::ok) return result;
  return server;
}
}
