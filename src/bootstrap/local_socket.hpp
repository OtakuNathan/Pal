#pragma once
#include "human_interjection.hpp"
#include "../include/pal_native/port.hpp"
#include "plugin_change.hpp"
#include "sidecar_once.hpp"
#include "dialogue_host.hpp"
#include "task_event.hpp"
#include "../persistence/background_inbox.hpp"
#include "cache_notice_projection.hpp"
#include "../channel/recovery_endpoint.hpp"
#include "../channel/active_message.hpp"
#include "../channel/hub_mount.hpp"
#include "../channel/human_presentation.hpp"
#include "../channel/tool_echo.hpp"
#include "../channel/user_route.hpp"
#include <functional>
#include <uv.h>

namespace pal::native_v1::channel {
enum class HubCode;
struct HubReceipt;
}
namespace pal::native_v1::bootstrap {
// Human channel presentation only. No network discovery, tool callbacks,
// arbitrary active sends or model-controlled routing enter this adapter.
enum class HumanInteractionKind { memory_review, model_confirmation, cache_notice, reset_confirmation, model_menu, control_panel };
struct HumanInteractionSelection {
  std::string id, token;
  std::optional<std::string> input;
  HumanInteractionKind kind = HumanInteractionKind::memory_review;
};
struct LocalSocketMessage {
  HumanEnvelope envelope;
  std::string request_id;
  std::optional<HumanInteractionSelection> interaction{};
  std::optional<channel::UserRoute> opening_route{};
  std::vector<background::Item> handoffs{};
};
struct LocalImmediateRequest {
  LocalSocketMessage message;
  HumanImmediateControl command;
};
enum class LocalSocketError { pending, again, stopped, listener_failed, receipt_failed };
enum class LocalDeliveryCode { ok, wrong_route, busy, invalid_frame, frame_limit, setup, io, timeout, cleanup, channel_owned };
enum class LocalDeliveryKind { terminal, preview };
using MaintenanceNoticeDone = std::function<void(LocalDeliveryCode)>;
using CacheNoticeDone = std::function<void(LocalDeliveryCode)>;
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
using LocalHubStage = channel::MountStage;
using LocalHubFailure = channel::MountFailure;
using LocalHubCloseReceipt = channel::MountCloseReceipt;
using HumanImmediateResolver = std::function<std::optional<HumanImmediateControl>(std::string)>;
// A provider adapter owns only physical input/output. It is constructed
// and destroyed on the resident owner lane. Its assigned scope prefix
// stays unique across the complete mounted group.

inline constexpr std::uint64_t human_scope_mask = (std::uint64_t{1} << human_scope_bits) - 1;
struct HumanRouteFacts {
  std::string reply_target, scope;
};
enum class IngressFence { ready, busy, failed, unsupported };
// The owner gathers eligible FIFO prefixes synchronously. Only the
// identifiers go through preflight. Commit functions never leave this stack.
struct InterjectionBatch {
  HumanReplyRoute opening;
  InterjectionKeys allowed;
  std::size_t room;
  InterjectionKeys keys{};
  std::vector<std::string> texts{};
  std::vector<std::function<void(InterjectionBatch*)>> commits{};
  std::vector<LocalDeliveryAdmission> receipts{};
  bool accepts(InterjectionKey const* key, std::size_t bytes) const noexcept {
    if(keys.size() >= 64 || bytes > room) return false;
    return allowed.empty() || (keys.size() < allowed.size() && allowed[keys.size()] == *key);
  }
  void append(InterjectionKey key, std::string text) {
    room -= text.size();
    keys.emplace_back(transfer::move(key));
    texts.emplace_back(transfer::move(text));
  }
};
using OpeningDone = sidecar_host::Once<bool>;
using FenceDone = sidecar_host::Once<IngressFence>;
class HumanPhysicalTransport {
  using Self = HumanPhysicalTransport;
  struct Operations {
    void (*cancel_open)(Self*) noexcept;
    void (*request_fence)(Self*, bool, FenceDone) noexcept;
    bool (*prepare)(Self*, std::string, OpeningDone) noexcept;
    bool (*start)(Self*, std::string, std::optional<std::string>) noexcept;
    ChannelCapabilities (*capabilities)(Self const*) noexcept;
    bool (*ready)(Self const*) noexcept;
    bool (*failed)(Self const*) noexcept;
    std::string (*auth_fields)(Self*) noexcept;
    IngressFence (*fence)(Self*, bool) noexcept;
    bool (*reserved)(Self const*) noexcept;
    std::size_t (*buffered_messages)(Self const*) noexcept;
    void (*interject)(Self*, InterjectionBatch*, std::size_t) noexcept;
    LocalSocketInput (*take)(Self*) noexcept;
    std::optional<LocalImmediateRequest> (*take_immediate)(Self*, bool, bool, HumanImmediateResolver) noexcept;
    LocalDeliveryAdmission (*deliver)(Self*, HumanReplyRoute, std::string, channel::HumanFrames) noexcept;
    LocalDeliveryAdmission (*deliver_immediate)(Self*, HumanReplyRoute, std::string, channel::HumanFrames) noexcept;
    LocalDeliveryAdmission (*present_attachment)(Self*, HumanReplyRoute, TaskAttachment) noexcept;
    bool (*tool_activity)(Self const*) noexcept;
    bool (*accepts_echo)(Self const*) noexcept;
    LocalDeliveryAdmission (*post_echo)(Self*, HumanReplyRoute, ir::Json) noexcept;
    LocalDeliveryAdmission (*present_preview)(Self*, HumanReplyRoute, channel::HumanFrames) noexcept;
    std::optional<LocalDeliveryReceipt> (*take_delivery)(Self*) noexcept;
    std::optional<HumanRouteFacts> (*task_default)(Self const*) noexcept;
    LocalDeliveryAdmission (*task_notice)(Self*, channel::UserRoute, std::string, TaskContent) noexcept;
    LocalDeliveryCode (*maintenance_notice)(Self*, channel::UserRoute, MaintenanceNoticeDone) noexcept;
    LocalDeliveryCode (*cache_notice)(Self*, channel::UserRoute, CacheNoticeProjection, CacheNoticeDone) noexcept;
    bool (*output_pending)(Self const*) noexcept;
    std::optional<HumanRouteFacts> (*route_facts)(Self*, HumanReplyRoute, std::string, std::string, std::string, bool) noexcept;
    void (*close_wakeup)(Self*, std::function<void()>) noexcept;
    bool (*close_started)(Self const*) noexcept;
    void (*begin_close)(Self*) noexcept;
    std::optional<bool> (*finish_close)(Self*) noexcept;
    bool (*close)(Self*) noexcept;
    void (*destroy)(Self*) noexcept;
  };
  Operations const* const ops_;
  template <class, class> friend class port::Instance;
  template <class, class> friend class port::Member;
  friend struct port::Release<Self>;
  explicit HumanPhysicalTransport(Operations const* ops) noexcept : ops_(ops) {}
  ~HumanPhysicalTransport() = default;
  template <class Box> static consteval Operations bind() {
    using Impl = typename Box::Target;
    return {.cancel_open =
                [](Self* self) noexcept {
                  if constexpr(requires { &Impl::cancel_open; }) Box::get(self)->cancel_open();
                },
            .request_fence =
                [](Self* self, bool pause, FenceDone done) noexcept {
                  if constexpr(requires { &Impl::request_fence; }) Box::get(self)->request_fence(pause, transfer::move(done));
                  else done(Box::get(self)->fence(pause));
                },
            .prepare =
                [](Self* self, std::string root, OpeningDone done) noexcept {
                  if constexpr(requires { &Impl::prepare_open; }) return Box::get(self)->prepare_open(transfer::move(root), transfer::move(done));
                  else return false;
                },
            .start = Box::template method<&Impl::start>(),
            .capabilities = Box::template method<&Impl::capabilities>(),
            .ready = Box::template method<&Impl::ready>(),
            .failed = Box::template method<&Impl::failed>(),
            .auth_fields = Box::template method<&Impl::auth_fields>(),
            .fence = Box::template method<&Impl::fence>(),
            .reserved = Box::template method<&Impl::reserved>(),
            .buffered_messages = Box::template method<&Impl::buffered_messages>(),
            .interject = Box::template method<&Impl::interject>(),
            .take = Box::template method<&Impl::take>(),
            .take_immediate = Box::template method<&Impl::take_immediate>(),
            .deliver = Box::template method<&Impl::deliver>(),
            .deliver_immediate = Box::template method<&Impl::deliver_immediate>(),
            .present_attachment = Box::template method<&Impl::present_attachment>(),
            .tool_activity = Box::template method<&Impl::tool_activity>(),
            .accepts_echo = Box::template method<&Impl::accepts_echo>(),
            .post_echo = Box::template method<&Impl::post_echo>(),
            .present_preview = Box::template method<&Impl::present_preview>(),
            .take_delivery = Box::template method<&Impl::take_delivery>(),
            .task_default = Box::template method<&Impl::task_default>(),
            .task_notice = Box::template method<&Impl::task_notice>(),
            .maintenance_notice = Box::template method<&Impl::maintenance_notice>(),
            .cache_notice = Box::template method<&Impl::cache_notice>(),
            .output_pending = Box::template method<&Impl::output_pending>(),
            .route_facts = Box::template method<&Impl::route_facts>(),
            .close_wakeup = Box::template method<&Impl::close_wakeup>(),
            .close_started = Box::template method<&Impl::close_started>(),
            .begin_close = Box::template method<&Impl::begin_close>(),
            .finish_close = Box::template method<&Impl::finish_close>(),
            .close = Box::template method<&Impl::close>(),
            .destroy = Box::destroy};
  }

public:
  HumanPhysicalTransport(HumanPhysicalTransport const&) = delete;
  HumanPhysicalTransport& operator=(HumanPhysicalTransport const&) = delete;
  void cancel_open() noexcept { ops_->cancel_open(this); }
  void request_fence(bool pause, FenceDone done) noexcept { ops_->request_fence(this, pause, transfer::move(done)); }
  bool prepare(std::string root, OpeningDone done) noexcept { return ops_->prepare(this, transfer::move(root), transfer::move(done)); }
  bool start(std::string root, std::optional<std::string> binding) noexcept { return ops_->start(this, transfer::move(root), transfer::move(binding)); }
  ChannelCapabilities capabilities() const noexcept { return ops_->capabilities(this); }
  bool ready() const noexcept { return ops_->ready(this); }
  bool failed() const noexcept { return ops_->failed(this); }
  std::string auth_fields() noexcept { return ops_->auth_fields(this); }
  IngressFence fence(bool pause) noexcept { return ops_->fence(this, transfer::move(pause)); }
  bool reserved() const noexcept { return ops_->reserved(this); }
  std::size_t buffered_messages() const noexcept { return ops_->buffered_messages(this); }
  void interject(InterjectionBatch* batch, std::size_t credits) noexcept { ops_->interject(this, batch, credits); }
  LocalSocketInput take() noexcept { return ops_->take(this); }
  std::optional<LocalImmediateRequest> take_immediate(bool interrupt, bool side, HumanImmediateResolver resolver) noexcept {
    return ops_->take_immediate(this, transfer::move(interrupt), transfer::move(side), transfer::move(resolver));
  }
  LocalDeliveryAdmission deliver(HumanReplyRoute route, std::string request, channel::HumanFrames frames) noexcept {
    return ops_->deliver(this, transfer::move(route), transfer::move(request), transfer::move(frames));
  }
  LocalDeliveryAdmission deliver_immediate(HumanReplyRoute route, std::string request, channel::HumanFrames frames) noexcept {
    return ops_->deliver_immediate(this, transfer::move(route), transfer::move(request), transfer::move(frames));
  }
  LocalDeliveryAdmission present_attachment(HumanReplyRoute route, TaskAttachment attachment) noexcept {
    return ops_->present_attachment(this, transfer::move(route), transfer::move(attachment));
  }
  bool tool_activity() const noexcept { return ops_->tool_activity(this); }
  // Echo never reserves preview or terminal receipts. Stream writes
  // consume their exact byte credit, provider mailboxes take detached data.
  bool accepts_echo() const noexcept { return ops_->accepts_echo(this); }
  LocalDeliveryAdmission post_echo(HumanReplyRoute route, ir::Json body) noexcept { return ops_->post_echo(this, transfer::move(route), transfer::move(body)); }
  LocalDeliveryAdmission present_preview(HumanReplyRoute route, channel::HumanFrames frames) noexcept {
    return ops_->present_preview(this, transfer::move(route), transfer::move(frames));
  }
  std::optional<LocalDeliveryReceipt> take_delivery() noexcept { return ops_->take_delivery(this); }
  std::optional<HumanRouteFacts> task_default() const noexcept { return ops_->task_default(this); }
  // Notices reserve a fresh ticket and settle with a terminal receipt.
  LocalDeliveryAdmission task_notice(channel::UserRoute route, std::string delivery, TaskContent content) noexcept {
    return ops_->task_notice(this, transfer::move(route), transfer::move(delivery), transfer::move(content));
  }
  LocalDeliveryCode maintenance_notice(channel::UserRoute route, MaintenanceNoticeDone done) noexcept {
    return ops_->maintenance_notice(this, transfer::move(route), transfer::move(done));
  }
  LocalDeliveryCode cache_notice(channel::UserRoute route, CacheNoticeProjection notice, CacheNoticeDone done) noexcept {
    return ops_->cache_notice(this, transfer::move(route), transfer::move(notice), transfer::move(done));
  }
  bool output_pending() const noexcept { return ops_->output_pending(this); }
  std::optional<HumanRouteFacts> route_facts(HumanReplyRoute route, std::string endpoint, std::string request, std::string session, bool remember) noexcept {
    return ops_->route_facts(this, transfer::move(route), transfer::move(endpoint), transfer::move(request), transfer::move(session), transfer::move(remember));
  }
  void close_wakeup(std::function<void()> wake) noexcept { return ops_->close_wakeup(this, transfer::move(wake)); }
  bool close_started() const noexcept { return ops_->close_started(this); }
  void begin_close() noexcept { return ops_->begin_close(this); }
  std::optional<bool> finish_close() noexcept { return ops_->finish_close(this); }
  // Only for a standalone synchronous join.
  bool close() noexcept { return ops_->close(this); }
};
struct ChannelGeneration {
  std::string first_ticket;
  bool matches(std::string_view ticket) const noexcept { return first_ticket == ticket; }
  bool operator==(ChannelGeneration other) const noexcept { return matches(other.first_ticket); }
};
enum class ChannelRelease { released, busy, stale, unsupported, failed };
using Released = sidecar_host::Once<ChannelRelease>;
class ExternalChannelFactoryPort {
  using Self = ExternalChannelFactoryPort;
  struct Operations {
    port::Owner<HumanPhysicalTransport> (*create)(Self*, uv_loop_s*, channel::ExternalChannelDeclaration, std::uint64_t) noexcept;
    std::optional<ChannelGeneration> (*generation)(Self const*, std::string) noexcept;
    bool (*admit)(Self*, std::vector<channel::ExternalChannelKind>) noexcept;
    bool (*refresh_menu)(Self*, channel::CommandMenu) noexcept;
    void (*release_async)(Self*, uv_loop_t*, std::string, ChannelGeneration, Released) noexcept;
    ChannelRelease (*release)(Self*, std::string, ChannelGeneration) noexcept;
    bool (*retire)(Self*, bool) noexcept;
    void (*destroy)(Self*) noexcept;
  };
  Operations const* const ops_;
  template <class, class> friend class port::Instance;
  friend struct port::Release<Self>;
  explicit ExternalChannelFactoryPort(Operations const* ops) noexcept : ops_(ops) {}
  ~ExternalChannelFactoryPort() = default;
  template <class Box> static consteval Operations bind() {
    using Impl = typename Box::Target;
    return {.create = Box::template method<&Impl::create>(),
            .generation = Box::template method<&Impl::generation>(),
            .admit =
                [](Self* self, std::vector<channel::ExternalChannelKind> kinds) noexcept {
                  if constexpr(requires { &Impl::admit; }) return Box::get(self)->admit(transfer::move(kinds));
                  else return false;
                },
            .refresh_menu = Box::template method<&Impl::refresh_menu>(),
            .release_async =
                [](Self* self, uv_loop_t* loop, std::string id, ChannelGeneration expected, Released done) noexcept {
                  if constexpr(requires { &Impl::release_async; })
                    Box::get(self)->release_async(loop, transfer::move(id), transfer::move(expected), transfer::move(done));
                  else done(Box::get(self)->release(transfer::move(id), transfer::move(expected)));
                },
            .release = Box::template method<&Impl::release>(),
            .retire = Box::template method<&Impl::retire>(),
            .destroy = Box::destroy};
  }

public:
  ExternalChannelFactoryPort(ExternalChannelFactoryPort const&) = delete;
  ExternalChannelFactoryPort& operator=(ExternalChannelFactoryPort const&) = delete;
  port::Owner<HumanPhysicalTransport> create(uv_loop_s* loop, channel::ExternalChannelDeclaration declaration, std::uint64_t scope_prefix) noexcept {
    return ops_->create(this, transfer::move(loop), transfer::move(declaration), transfer::move(scope_prefix));
  }
  std::optional<ChannelGeneration> generation(std::string provider) const noexcept { return ops_->generation(this, transfer::move(provider)); }
  bool admit(std::vector<channel::ExternalChannelKind> kinds) noexcept { return ops_->admit(this, transfer::move(kinds)); }
  bool refresh_menu(channel::CommandMenu menu) noexcept { return ops_->refresh_menu(this, transfer::move(menu)); }
  void release_async(uv_loop_t* loop, std::string id, ChannelGeneration generation, Released done) noexcept {
    ops_->release_async(this, loop, transfer::move(id), transfer::move(generation), transfer::move(done));
  }
  ChannelRelease release(std::string provider, ChannelGeneration generation) noexcept {
    return ops_->release(this, transfer::move(provider), transfer::move(generation));
  }
  // Finalize on the owner loop only after the physical joins.
  bool retire(bool all_joined) noexcept { return ops_->retire(this, transfer::move(all_joined)); }
};
using ChannelValidation = std::function<std::optional<std::string>(channel::ExternalChannelKind)>;
struct ExternalChannelFactory {
  std::vector<channel::ExternalChannelKind> kinds;
  port::Owner<ExternalChannelFactoryPort> port;
  channel::ExternalProviderSource source = channel::ExternalProviderSource::declared_manifest;
  ChannelValidation validate{};
  std::map<std::string, std::string> refused{};
};
class LocalFramedSocket;
class LocalHumanSocket final {
  class Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit LocalHumanSocket(uv_loop_t*);
  LocalHumanSocket(uv_loop_t*, channel::HubDirectoryAccess);
  ~LocalHumanSocket();
  LocalHumanSocket(LocalHumanSocket const&) = delete;
  [[nodiscard]] std::optional<LocalHubFailure> start(std::string root, std::optional<channel::LocalSocketDeclaration> configured);
  [[nodiscard]] std::optional<LocalHubFailure> start(std::string root) { return start(transfer::move(root), {}); }

  [[nodiscard]] std::optional<LocalHubFailure> start_group(std::string root, channel::LocalSocketPlan declarations);
  [[nodiscard]] std::optional<LocalHubFailure> start_provider_group(std::string root, channel::ConfiguredChannelPlan declarations, ExternalChannelFactory);
  [[nodiscard]] std::optional<LocalHubFailure> start_provider_group(std::string root, channel::ConfiguredChannelPlan declarations) {
    return start_provider_group(transfer::move(root), transfer::move(declarations), {});
  }

  [[nodiscard]] std::optional<std::string> endpoint(HumanReplyRoute route) const;
  [[nodiscard]] ChannelCapabilities capabilities(HumanReplyRoute route) const noexcept;
  [[nodiscard]] std::optional<channel::UserRoute> user_route(HumanReplyRoute, std::string request, std::string session, bool remember);
  [[nodiscard]] std::optional<channel::UserRoute> user_route(HumanReplyRoute route, std::string request, std::string session) {
    return user_route(transfer::move(route), transfer::move(request), transfer::move(session), false);
  }

  [[nodiscard]] bool refresh_menu(channel::CommandMenu) noexcept;
  [[nodiscard]] std::optional<std::string> admit_provider(ChannelAdmission);
  void change_provider(std::string, ToolPluginAction, PluginChangeDone);
  [[nodiscard]] std::string auth_fields(std::string) const;
  void change_endpoint(std::string, ToolPluginAction, PluginChangeDone);
  void poll_provider_change();
  [[nodiscard]] channel::HubReceipt lifecycle() const noexcept;
  [[nodiscard]] channel::HubDirectoryView hub_view() const;
  [[nodiscard]] LocalSocketInput take();
  [[nodiscard]] bool ready() const noexcept;
  // Explicit human controls and one independent side question may use
  // separate peer reply routes. Ordinary FIFO input remains deferred.
  [[nodiscard]] std::vector<LocalDeliveryAdmission> interject(HumanReplyRoute, InterjectionAccess);
  [[nodiscard]] std::optional<LocalImmediateRequest> take_immediate(bool interrupt_allowed, bool side_allowed, HumanImmediateResolver resolver);
  [[nodiscard]] std::optional<LocalImmediateRequest> take_immediate(bool interrupt_allowed, bool side_allowed) {
    return take_immediate(interrupt_allowed, side_allowed, {});
  }

  [[nodiscard]] std::size_t buffered_messages() const;
  [[nodiscard]] LocalDeliveryAdmission deliver_immediate(HumanReplyRoute, std::string request_id, channel::HumanFrames frames);
  // Admission transfers one bounded batch into the exact peer outbox.
  // Physical send/completion is independent; no provider operation retries.
  [[nodiscard]] LocalDeliveryAdmission present_attachment(HumanReplyRoute, TaskAttachment);
  // A preview is optional local presentation, not terminal admission.
  [[nodiscard]] LocalDeliveryAdmission present_preview(HumanReplyRoute, channel::HumanFrames);
  // No receipt when the provider has no echo transport.
  [[nodiscard]] bool tool_activity(HumanReplyRoute) const noexcept;
  [[nodiscard]] std::optional<LocalDeliveryAdmission> post_echo(HumanReplyRoute, channel::ToolEcho);
  [[nodiscard]] LocalDeliveryAdmission present_delta(HumanReplyRoute, std::string text);
  [[nodiscard]] LocalDeliveryAdmission deliver(HumanReplyRoute, std::string request_id, channel::HumanFrames frames);
  [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery();
  using ActiveAdmission = std::variant<channel::MessageAdmission, LocalDeliveryAdmission>;
  [[nodiscard]] ActiveAdmission active_message(channel::ActiveMessage message, std::optional<HumanReplyRoute> origin);
  [[nodiscard]] std::optional<ToolPluginReceipt> initial_provider(std::string id) const;
  [[nodiscard]] channel::HubObservation channel_inventory(std::string detail) const;
  [[nodiscard]] channel::TaskDestinations task_destinations(bool include_unbound) const noexcept;
  [[nodiscard]] LocalDeliveryAdmission task_notice(channel::UserRoute, std::string delivery_id, TaskContent content) noexcept;
  [[nodiscard]] LocalDeliveryCode maintenance_notice(channel::UserRoute, MaintenanceNoticeDone) noexcept;
  [[nodiscard]] LocalDeliveryCode cache_notice(channel::UserRoute, CacheNoticeProjection, CacheNoticeDone) noexcept;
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
  std::optional<memory::index_refresh::Request> refresh;
  std::optional<memory::l3_inventory::SwapStatusQuery> swap;
  std::optional<ProviderLifecycleRequest> provider{};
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
