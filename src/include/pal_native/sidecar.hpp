#pragma once
#include "transfer.hpp"
#include <portal/rpc/typed.h>
#include <cstdint>
#include <string>
namespace pal::native_v1::sidecar {
namespace w = portal::wire;
namespace rpc = portal::typed_rpc;
inline constexpr w::limits limits{2 * 1024 * 1024};
struct Receipt {
  std::uint64_t attachment{}, serial{};
  bool accepted{};
  std::string body;
};
}
#define PAL_REPLY_FIELDS(X, T)                                                                                                                                 \
  X(T, 1, attachment, portal::wire::u64) X(T, 2, serial, portal::wire::u64) X(T, 3, accepted, portal::wire::boolean) X(T, 4, body, portal::wire::blob<1048576>)
PORTAL_WIRE_RECORD(pal::native_v1::sidecar::Receipt, 0x504c1101, 1, PAL_REPLY_FIELDS);
#undef PAL_REPLY_FIELDS
namespace pal::native_v1::sidecar {
// Each stream belongs to one host-issued attachment. The monotonically
// increasing serial is independent of the model's call ID.
#define PAL_SIDECAR(name, id, bound) using name = rpc::method<id, 1, w::record<Receipt>, w::u64, w::u64, w::blob<bound>>;
#include "sidecar.def"
#undef PAL_SIDECAR
struct Request {
  std::uint64_t method{}, attachment{}, serial{};
  std::string body;
};
template <class M> inline w::result<Request> unpack(rpc::envelope e) noexcept {
  w::result<Request> result;
  if(e.revision != M::revision || e.fingerprint != M::fingerprint()) {
    result.error = w::errc::incompatible_schema;
    return result;
  }
  typename M::arguments args{};
  w::reader r(e.payload, limits);
  if(!M::read_args(r, args, std::make_index_sequence<M::arity>{}) || !r.empty() || !std::get<0>(args) || !std::get<1>(args)) {
    result.error = w::errc::malformed;
    return result;
  }
  return {w::errc::ok, {M::id, std::get<0>(args), std::get<1>(args), std::get<2>(transfer::move(args))}};
}
inline w::result<Request> decode(w::view bytes) noexcept {
  rpc::envelope e;
  w::result<Request> result;
  result.error = rpc::read_envelope(bytes, rpc::request_magic, e, limits);
  if(!result) return result;
  switch(e.method_id) {
#define PAL_SIDECAR(name, id, bound)                                                                                                                           \
  case id:                                                                                                                                                     \
    return unpack<name>(e);
#include "sidecar.def"
#undef PAL_SIDECAR
  default:
    result.error = w::errc::incompatible_schema;
    return result;
  }
}
inline w::result<Receipt> read_reply(w::view bytes, std::uint64_t method) noexcept {
  switch(method) {
#define PAL_SIDECAR(name, id, bound)                                                                                                                           \
  case id:                                                                                                                                                     \
    return rpc::decode_response<name>(bytes, limits);
#include "sidecar.def"
#undef PAL_SIDECAR
  default:
    w::result<Receipt> result;
    result.error = w::errc::incompatible_schema;
    return result;
  }
}
inline w::errc respond(w::bytes* bytes, std::uint64_t method, Receipt value) noexcept {
  if(!bytes || !value.serial || !value.attachment) return w::errc::invalid_value;
  switch(method) {
#define PAL_SIDECAR(name, id, bound)                                                                                                                           \
  case id:                                                                                                                                                     \
    return rpc::encode_response<name>(*bytes, value, limits);
#include "sidecar.def"
#undef PAL_SIDECAR
  default:
    return w::errc::incompatible_schema;
  }
}
}
