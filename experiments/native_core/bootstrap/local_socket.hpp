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
enum class LocalDeliveryCode { ok, wrong_route, busy, invalid_frame, frame_limit, setup, io, timeout, cleanup };
enum class LocalDeliveryKind { terminal, preview };
struct LocalDeliveryAdmission {
  LocalDeliveryCode code;
  HumanReplyRoute route;
  std::size_t total{};
  LocalDeliveryKind kind = LocalDeliveryKind::terminal;
  [[nodiscard]] bool accepted() const noexcept { return code == LocalDeliveryCode::ok; }
};
struct LocalDeliveryReceipt {
  LocalDeliveryCode code;
  HumanReplyRoute route;
  std::size_t written{}, total{};
  int system{}, cleanup{};
  LocalDeliveryKind kind = LocalDeliveryKind::terminal;
  std::size_t preview_bytes{};
};
using LocalSocketInput = std::variant<LocalSocketMessage, LocalSocketError, LocalDeliveryAdmission, LocalDeliveryReceipt>;
class LocalHumanSocket final {
  class Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit LocalHumanSocket(uv_loop_t*);
  ~LocalHumanSocket();
  LocalHumanSocket(LocalHumanSocket const&) = delete;
  [[nodiscard]] bool start(std::string root);
  [[nodiscard]] LocalSocketInput take();
  // A separate private human peer can request interruption of the one
  // active ordinary turn. Other FIFO input remains deferred.
  [[nodiscard]] std::optional<LocalSocketMessage> take_interrupt();
  [[nodiscard]] LocalDeliveryAdmission deliver_interrupt(HumanReplyRoute, std::string request_id, std::vector<ir::Json> frames);
  // Admission transfers one bounded batch into the exact peer outbox.
  // Physical send/completion is independent; no provider operation retries.
  // A preview is optional local presentation, not terminal admission.
  [[nodiscard]] LocalDeliveryAdmission present_delta(HumanReplyRoute, std::string text);
  [[nodiscard]] LocalDeliveryAdmission deliver(HumanReplyRoute, std::string request_id, std::vector<ir::Json> frames);
  [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery();
  [[nodiscard]] bool output_pending() const noexcept;
  [[nodiscard]] bool close() noexcept;
};
}
