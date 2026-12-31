#pragma once
#include "transfer.hpp"
#ifdef PAL_LIMITED_CPP
#define DOCK_LIMITED_CPP 1
#endif
#include <dock/transfer.hpp>

namespace pal::native_v1::sidecar {
namespace w = portal::wire;
namespace rpc = portal::typed_rpc;
using dock::limits;
using dock::Receipt;
using dock::Request;
#define PAL_SIDECAR(name, id, bound) using name = dock::Method<id, bound>;
#include "sidecar.def"
#undef PAL_SIDECAR

// One bus, multiple independently declared driver contracts. The method
// catalogue describes codecs, never permissions or active routing.
using Tools = dock::Interface<Invoke, Cancel, Commit, Abort, Acknowledge, Decision, Snapshot>;
using Events = dock::Interface<Observation, Deadline, Task, PostEvent>;
using Controls = dock::Interface<Control, Projection, Configure, Turn, Links>;
using Channels = dock::Interface<Deliver, Receive, Attachment, Menu>;
using Memory = dock::Interface<Review, Recall, Mutation, Tokenize>;
using TextInput = dock::Interface<Text>;
using Peers = dock::Interface<Peer, Acquire>;
using Bus = dock::Protocol<Tools, Events, Controls, Channels, Memory, TextInput, Peers>;
#define PAL_SIDECAR(name, id, bound) static_assert(Bus::supports(dock::Descriptor::of<name>()));
#include "sidecar.def"
#undef PAL_SIDECAR
template <class M> constexpr dock::Credit credit() noexcept {
  constexpr bool reserved = std::is_same_v<M, Cancel> || std::is_same_v<M, Commit> || std::is_same_v<M, Abort> || std::is_same_v<M, Acknowledge> ||
                            std::is_same_v<M, Decision> || std::is_same_v<M, ProbeIdle> || std::is_same_v<M, Shutdown> || std::is_same_v<M, Drain>;
  return reserved ? dock::Credit::reserved : dock::Credit::ordinary;
}
inline constexpr auto decode = Bus::decode;
inline constexpr auto respond = Bus::respond;
inline constexpr auto read_reply = Bus::read_reply;
}
