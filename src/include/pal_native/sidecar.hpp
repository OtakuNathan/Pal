#pragma once
#include "transfer.hpp"
#ifdef PAL_LIMITED_CPP
#define SOFTUSB_LIMITED_CPP 1
#endif
#include <softusb/transfer.hpp>

namespace pal::native_v1::sidecar {
namespace w = portal::wire;
namespace rpc = portal::typed_rpc;
using softusb::limits;
using softusb::Receipt;
using softusb::Request;
#define PAL_SIDECAR(name, id, bound) using name = softusb::Method<id, bound>;
#include "sidecar.def"
#undef PAL_SIDECAR

// One bus, multiple independently declared driver contracts. The method
// catalogue describes codecs, never permissions or active routing.
using Tools = softusb::Interface<Invoke, Cancel, Commit, Abort, Acknowledge, Decision, Snapshot>;
using Events = softusb::Interface<Observation, Deadline, Task, PostEvent>;
using Controls = softusb::Interface<Control, Projection, Configure, Turn, Links>;
using Channels = softusb::Interface<Deliver, Receive, Attachment, Menu>;
using Memory = softusb::Interface<Review, Recall, Mutation, Tokenize>;
using TextInput = softusb::Interface<Text>;
using Peers = softusb::Interface<Peer, Acquire>;
using Bus = softusb::Protocol<Tools, Events, Controls, Channels, Memory, TextInput, Peers>;
#define PAL_SIDECAR(name, id, bound) static_assert(Bus::supports(softusb::Descriptor::of<name>()));
#include "sidecar.def"
#undef PAL_SIDECAR
template <class M> constexpr softusb::Credit credit() noexcept {
  constexpr bool reserved = std::is_same_v<M, Cancel> || std::is_same_v<M, Commit> || std::is_same_v<M, Abort> || std::is_same_v<M, Acknowledge> ||
                            std::is_same_v<M, Decision> || std::is_same_v<M, ProbeIdle> || std::is_same_v<M, Shutdown> || std::is_same_v<M, Drain>;
  return reserved ? softusb::Credit::reserved : softusb::Credit::ordinary;
}
inline constexpr auto decode = Bus::decode;
inline constexpr auto respond = Bus::respond;
inline constexpr auto read_reply = Bus::read_reply;
}
