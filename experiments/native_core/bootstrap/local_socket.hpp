#pragma once
#include "dialogue_host.hpp"
#include "../channel/recovery_endpoint.hpp"
#include "../channel/hub_access.hpp"
#include <functional>
#include <uv.h>

namespace pal::native_v1::channel {
enum class HubCode;
struct HubReceipt;
}
namespace pal::native_v1::bootstrap {
// Local human channel only. No network discovery, remote endpoints, tool
// callbacks, active sends or model-controlled messages enter this adapter.
struct LocalSocketMessage {
  HumanEnvelope envelope;
  std::string request_id;
};
struct LocalImmediateRequest {
  LocalSocketMessage message;
  HumanImmediateControl command;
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
enum class LocalHubStage { discover, transition, transport_setup, register_transport, publish, withdraw, transport_cleanup, retire };
struct LocalHubFailure {
  LocalHubStage stage;
  std::optional<channel::HubCode> hub{}, compensation{};
};
// A pending physical close is not a successful hub retirement.
struct LocalHubCloseReceipt {
  bool ready = false;
  std::optional<LocalHubFailure> failure;
};
using HumanImmediateResolver = std::function<std::optional<HumanImmediateControl>(std::string)>;
class LocalFramedSocket;
class LocalHumanSocket final {
  class Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit LocalHumanSocket(uv_loop_t*);
  LocalHumanSocket(uv_loop_t*, channel::HubDirectoryAccess);
  ~LocalHumanSocket();
  LocalHumanSocket(LocalHumanSocket const&) = delete;
  [[nodiscard]] std::optional<LocalHubFailure> start(std::string root, std::optional<channel::LocalSocketDeclaration> configured = {});
  [[nodiscard]] std::optional<LocalHubFailure> start_group(std::string root, channel::LocalSocketPlan declarations);
  [[nodiscard]] std::optional<std::string> endpoint(HumanReplyRoute route) const;
  [[nodiscard]] channel::HubReceipt lifecycle() const noexcept;
  [[nodiscard]] LocalSocketInput take();
  [[nodiscard]] bool ready() const noexcept;
  // Explicit human controls and one independent side question may use
  // separate peer reply routes. Ordinary FIFO input remains deferred.
  [[nodiscard]] std::optional<LocalImmediateRequest> take_immediate(bool interrupt_allowed, bool side_allowed = false,
                                                                    HumanImmediateResolver const& resolver = {});
  [[nodiscard]] std::size_t buffered_messages() const;
  [[nodiscard]] LocalDeliveryAdmission deliver_immediate(HumanReplyRoute, std::string request_id, std::vector<ir::Json> frames);
  // Admission transfers one bounded batch into the exact peer outbox.
  // Physical send/completion is independent; no provider operation retries.
  // A preview is optional local presentation, not terminal admission.
  [[nodiscard]] LocalDeliveryAdmission present_delta(HumanReplyRoute, std::string text);
  [[nodiscard]] LocalDeliveryAdmission deliver(HumanReplyRoute, std::string request_id, std::vector<ir::Json> frames);
  [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery();
  [[nodiscard]] bool output_pending() const noexcept;
  // The same owner loop receives wake notifications when physical
  // retirement is ready to join; callbacks only schedule observation.
  [[nodiscard]] bool close_wakeup(std::function<void()>) noexcept;
  [[nodiscard]] LocalHubCloseReceipt begin_close() noexcept;
  [[nodiscard]] LocalHubCloseReceipt poll_close() noexcept;
  [[nodiscard]] std::optional<LocalHubFailure> close() noexcept;
};
// The separate local configuration protocol has no human-message or
// arbitrary method route. It reuses only the framed socket machinery.
struct LocalConfigurationMessage {
  HumanReplyRoute route;
  std::string request_id;
  ConfigurationQuery query;
  std::optional<model::cache_configuration::Patch> cache;
};
using LocalConfigurationInput = std::variant<LocalConfigurationMessage, LocalSocketError, LocalDeliveryAdmission, LocalDeliveryReceipt>;
class LocalConfigurationSocket final {
  std::unique_ptr<LocalFramedSocket> impl_;

public:
  explicit LocalConfigurationSocket(uv_loop_t*);
  ~LocalConfigurationSocket();
  LocalConfigurationSocket(LocalConfigurationSocket const&) = delete;
  [[nodiscard]] bool start(std::string root);
  [[nodiscard]] LocalConfigurationInput take();
  [[nodiscard]] bool ready() const noexcept;
  [[nodiscard]] LocalDeliveryAdmission deliver(HumanReplyRoute, std::string request_id, ir::Json response);
  [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery();
  [[nodiscard]] bool output_pending() const noexcept;
  void close_wakeup(std::function<void()>);
  void begin_close() noexcept;
  [[nodiscard]] std::optional<bool> poll_close() noexcept;
  [[nodiscard]] bool close() noexcept;
};
}
