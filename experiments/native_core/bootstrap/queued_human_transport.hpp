#pragma once
#include "local_socket.hpp"

namespace pal::native_v1::bootstrap {
// The language edge exchanges detached, normalized values only. These calls
// are bounded non-blocking queue operations, never physical network I/O.
struct QueuedHumanInput {
  std::string actor, request;
  std::uint64_t route_token;
  std::variant<std::string, history::HumanBody> body;
  std::optional<HumanInteractionSelection> interaction{};
};
struct QueueRouteKey {
  std::string request;
  std::uint64_t token;
};
struct QueueRouteSnapshot {
  std::optional<std::string> reply_target;
};
struct QueueOpenReceipt {
  int fd = -1;
  bool interactive = false;
};
enum class QueueRead { empty, failed };
using QueuedHumanIngress = std::variant<QueueRead, QueuedHumanInput>;
struct QueuedHumanPresentation {
  std::uint64_t ticket;
  std::string request;
  std::uint64_t route_token;
  channel::HumanFrames frames;
  std::size_t extent;
  LocalDeliveryKind kind;
};
struct QueuedHumanReceipt {
  std::uint64_t ticket;
  LocalDeliveryCode code;
  std::size_t written;
};
using QueuedHumanDelivery = std::variant<QueueRead, QueuedHumanReceipt>;
class HumanQueuePort {
public:
  virtual bool open(std::string root, channel::ExternalChannelDeclaration) noexcept = 0;
  virtual bool interaction_capable() const noexcept { return false; }
  virtual int wake_fd() noexcept = 0; // nonblocking pipe, live until close
  virtual QueuedHumanIngress take_input() noexcept = 0;
  // Only the owner of an exact live reply exports private persistence facts.
  // Missing authority is a typed refusal, never a fabricated empty target.
  virtual QueueRouteSnapshot route_snapshot(QueueRouteKey) noexcept = 0;
  virtual LocalDeliveryCode submit(QueuedHumanPresentation) noexcept = 0;
  virtual QueuedHumanDelivery take_receipt() noexcept = 0;
  virtual bool close() noexcept = 0;
  virtual ~HumanQueuePort() = default;
};
// Construction is on the resident lane; the queue port and its native
// transport are both uniquely owned by that slot.
std::unique_ptr<HumanPhysicalTransport> make_queued_human_transport(uv_loop_s&, channel::ExternalChannelDeclaration, std::uint64_t prefix,
                                                                    std::unique_ptr<HumanQueuePort>) noexcept;
}
