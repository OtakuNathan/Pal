#pragma once
#include "dialogue_host.hpp"
#include <uv.h>

namespace pal::native_v1::bootstrap {
// Local human channel only. No network discovery, remote endpoints, tool
// callbacks, active sends or model-controlled messages enter this adapter.
struct LocalSocketMessage {
  HumanEnvelope envelope;
  std::string request_id;
};
enum class LocalSocketError { pending, again, stopped, listener_failed };
using LocalSocketInput = std::variant<LocalSocketMessage, LocalSocketError>;
class LocalHumanSocket final {
  class Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit LocalHumanSocket(uv_loop_t*);
  ~LocalHumanSocket();
  LocalHumanSocket(LocalHumanSocket const&) = delete;
  [[nodiscard]] bool start(std::string root);
  [[nodiscard]] LocalSocketInput take();
  // The caller supplies the exact accepted route/id and presentation.
  // A physical delivery failure is separate from the business outcome.
  [[nodiscard]] bool deliver(HumanReplyRoute, std::string request_id, std::vector<ir::Json> frames);
  [[nodiscard]] bool close() noexcept;
};
}
