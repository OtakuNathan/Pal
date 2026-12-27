#pragma once
#include "human_interjection.hpp"
#include "plugin_change.hpp"
#include "dialogue_host.hpp"
#include "task_event.hpp"
#include "../persistence/background_inbox.hpp"
#include "cache_notice_projection.hpp"
#include "../channel/recovery_endpoint.hpp"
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
enum class HumanInteractionKind {
    memory_review,
    model_confirmation,
    cache_notice,
    reset_confirmation,
    model_menu,
    control_panel
};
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
enum class LocalDeliveryCode {
    ok,
    wrong_route,
    busy,
    invalid_frame,
    frame_limit,
    setup,
    io,
    timeout,
    cleanup
};
enum class LocalDeliveryKind { terminal, preview };
using MaintenanceNoticeDone = std::function<void(LocalDeliveryCode)>;
using CacheNoticeDone = std::function<void(LocalDeliveryCode)>;
struct LocalDeliveryAdmission {
    LocalDeliveryCode code;
    HumanReplyRoute route;
    std::size_t total{};
    LocalDeliveryKind kind = LocalDeliveryKind::terminal;
    [[nodiscard]] bool accepted() const noexcept {
        return code == LocalDeliveryCode::ok;
    }
};
struct LocalDeliveryReceipt {
    LocalDeliveryCode code;
    HumanReplyRoute route;
    std::size_t written{}, total{};
    int system{}, cleanup{};
    LocalDeliveryKind kind = LocalDeliveryKind::terminal;
    std::size_t preview_bytes{};
};
using LocalSocketInput = std::variant<LocalSocketMessage, LocalSocketError, LocalDeliveryAdmission,
                                      LocalDeliveryReceipt>;
using LocalHubStage = channel::MountStage;
using LocalHubFailure = channel::MountFailure;
using LocalHubCloseReceipt = channel::MountCloseReceipt;
using HumanImmediateResolver = std::function<std::optional<HumanImmediateControl>(std::string)>;
// A provider adapter owns only physical input/output. It is constructed
// and destroyed on the resident owner lane. Its assigned scope prefix
// stays unique across the complete mounted group.
inline constexpr unsigned human_scope_bits = 48;
inline constexpr std::uint64_t human_scope_mask = (std::uint64_t{1} << human_scope_bits) - 1;
struct HumanRouteFacts {
    std::string reply_target, scope;
};
enum class IngressFence { ready, busy, failed, unsupported };
class HumanPhysicalTransport {
  public:
    virtual bool start(std::string root, std::optional<std::string> binding) noexcept = 0;
    virtual bool interaction_capable() const noexcept {
        return false;
    }
    virtual bool model_confirmation_capable() const noexcept {
        return false;
    }
    virtual bool reset_confirmation_capable() const noexcept {
        return false;
    }
    virtual bool model_menu_capable() const noexcept {
        return false;
    }
    virtual bool control_panel_capable() const noexcept {
        return false;
    }
    virtual bool cache_notice_capable() const noexcept {
        return false;
    }
    virtual bool cache_hot_result_capable() const noexcept {
        return false;
    }
    virtual bool ready() const noexcept = 0;
    virtual std::string auth_fields() noexcept {
        return {};
    }
    virtual IngressFence fence(bool) noexcept {
        return IngressFence::unsupported;
    }
    virtual bool reserved() const noexcept = 0;
    virtual std::size_t buffered_messages() const noexcept = 0;
    virtual std::vector<LocalDeliveryAdmission> interject(HumanReplyRoute, InterjectionAccess,
                                                          std::size_t) noexcept {
        return {};
    }
    virtual LocalSocketInput take() noexcept = 0;
    virtual std::optional<LocalImmediateRequest>
    take_immediate(bool interrupt, bool side, HumanImmediateResolver) noexcept = 0;
    virtual LocalDeliveryAdmission deliver(HumanReplyRoute, std::string request,
                                           channel::HumanFrames) noexcept = 0;
    virtual LocalDeliveryAdmission deliver_immediate(HumanReplyRoute, std::string request,
                                                     channel::HumanFrames) noexcept = 0;
    virtual LocalDeliveryAdmission present_attachment(HumanReplyRoute route,
                                                      TaskAttachment) noexcept {
        return {LocalDeliveryCode::wrong_route, route, 0, LocalDeliveryKind::preview};
    }
    // A provider mailbox accepts detached data without reserving a normal
    // preview/terminal receipt. Local stream writes use their exact byte credit.
    virtual bool tool_activity() const noexcept {
        return false;
    }
    virtual bool accepts_echo() const noexcept {
        return false;
    }
    virtual LocalDeliveryAdmission post_echo(HumanReplyRoute route, ir::Json) noexcept {
        return {LocalDeliveryCode::wrong_route, route, 0, LocalDeliveryKind::preview};
    }
    virtual LocalDeliveryAdmission present_preview(HumanReplyRoute,
                                                   channel::HumanFrames) noexcept = 0;
    virtual std::optional<LocalDeliveryReceipt> take_delivery() noexcept = 0;
    // A notice gets a fresh transport ticket. Its admission and subsequent
    // physical receipt use the same accounting as a human terminal batch.
    virtual std::optional<HumanRouteFacts> task_default() const noexcept {
        return {};
    }
    virtual LocalDeliveryAdmission task_notice(channel::UserRoute, std::string,
                                               TaskContent) noexcept {
        return {LocalDeliveryCode::wrong_route, {}};
    }
    virtual LocalDeliveryCode maintenance_notice(channel::UserRoute,
                                                 MaintenanceNoticeDone) noexcept {
        return LocalDeliveryCode::wrong_route;
    }
    virtual LocalDeliveryCode cache_notice(channel::UserRoute, CacheNoticeProjection,
                                           CacheNoticeDone) noexcept {
        return LocalDeliveryCode::wrong_route;
    }
    virtual bool output_pending() const noexcept = 0;
    virtual std::optional<HumanRouteFacts> route_facts(HumanReplyRoute, std::string endpoint,
                                                       std::string request, std::string session,
                                                       bool remember) noexcept = 0;
    virtual void close_wakeup(std::function<void()>) noexcept = 0;
    virtual bool close_started() const noexcept = 0;
    virtual void begin_close() noexcept = 0;
    virtual std::optional<bool> finish_close() noexcept = 0;
    virtual bool close() noexcept = 0; // only standalone synchronous join
    virtual ~HumanPhysicalTransport() = default;
};
struct ChannelGeneration {
    std::string first_ticket;
    bool matches(std::string_view ticket) const noexcept {
        return first_ticket == ticket;
    }
    bool operator==(ChannelGeneration other) const noexcept {
        return matches(other.first_ticket);
    }
};
enum class ChannelRelease { released, busy, stale, unsupported, failed };
class ExternalChannelFactoryPort {
  public:
    virtual std::unique_ptr<HumanPhysicalTransport> create(uv_loop_s*,
                                                           channel::ExternalChannelDeclaration,
                                                           std::uint64_t scope_prefix) noexcept = 0;
    virtual std::optional<ChannelGeneration> generation(std::string) const noexcept {
        return {};
    }
    virtual bool refresh_menu(channel::CommandMenu) noexcept {
        return false;
    }
    virtual ChannelRelease release(std::string, ChannelGeneration) noexcept {
        return ChannelRelease::unsupported;
    }
    // Called once on the owner lane after every physical slot has joined.
    // A language owner may only finalize if exact physical cleanup succeeded.
    virtual bool retire(bool all_joined) noexcept {
        return all_joined;
    }
    virtual ~ExternalChannelFactoryPort() = default;
};
struct ExternalChannelFactory {
    std::vector<channel::ExternalChannelKind> kinds;
    std::unique_ptr<ExternalChannelFactoryPort> port;
    channel::ExternalProviderSource source = channel::ExternalProviderSource::declared_manifest;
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
    [[nodiscard]] std::optional<LocalHubFailure>
    start(std::string root, std::optional<channel::LocalSocketDeclaration> configured = {});
    [[nodiscard]] std::optional<LocalHubFailure> start_group(std::string root,
                                                             channel::LocalSocketPlan declarations);
    [[nodiscard]] std::optional<LocalHubFailure>
    start_provider_group(std::string root, channel::ConfiguredChannelPlan declarations,
                         ExternalChannelFactory = {});
    [[nodiscard]] std::optional<std::string> endpoint(HumanReplyRoute route) const;
    [[nodiscard]] bool interaction_capable(HumanReplyRoute route) const noexcept;
    [[nodiscard]] bool model_confirmation_capable(HumanReplyRoute route) const noexcept;
    [[nodiscard]] bool reset_confirmation_capable(HumanReplyRoute route) const noexcept;
    [[nodiscard]] bool model_menu_capable(HumanReplyRoute route) const noexcept;
    [[nodiscard]] bool control_panel_capable(HumanReplyRoute route) const noexcept;
    [[nodiscard]] bool cache_notice_capable(HumanReplyRoute route) const noexcept;
    [[nodiscard]] bool cache_hot_result_capable(HumanReplyRoute route) const noexcept;
    [[nodiscard]] std::optional<channel::UserRoute>
    user_route(HumanReplyRoute, std::string request, std::string session, bool remember = false);
    [[nodiscard]] bool refresh_menu(channel::CommandMenu) noexcept;
    void change_provider(std::string, ToolPluginAction, PluginChangeDone);
    [[nodiscard]] std::string auth_fields(std::string) const;
    void change_endpoint(std::string, ToolPluginAction, PluginChangeDone);
    [[nodiscard]] bool poll_provider_change();
    [[nodiscard]] channel::HubReceipt lifecycle() const noexcept;
    [[nodiscard]] channel::HubDirectoryView hub_view() const;
    [[nodiscard]] LocalSocketInput take();
    [[nodiscard]] bool ready() const noexcept;
    // Explicit human controls and one independent side question may use
    // separate peer reply routes. Ordinary FIFO input remains deferred.
    [[nodiscard]] std::vector<LocalDeliveryAdmission> interject(HumanReplyRoute,
                                                                InterjectionAccess);
    [[nodiscard]] std::optional<LocalImmediateRequest>
    take_immediate(bool interrupt_allowed, bool side_allowed = false,
                   HumanImmediateResolver resolver = {});
    [[nodiscard]] std::size_t buffered_messages() const;
    [[nodiscard]] LocalDeliveryAdmission deliver_immediate(HumanReplyRoute, std::string request_id,
                                                           channel::HumanFrames frames);
    // Admission transfers one bounded batch into the exact peer outbox.
    // Physical send/completion is independent; no provider operation retries.
    [[nodiscard]] LocalDeliveryAdmission present_attachment(HumanReplyRoute, TaskAttachment);
    // A preview is optional local presentation, not terminal admission.
    [[nodiscard]] LocalDeliveryAdmission present_preview(HumanReplyRoute, channel::HumanFrames);
    // No receipt when the provider has no echo transport.
    [[nodiscard]] bool tool_activity(HumanReplyRoute) const noexcept;
    [[nodiscard]] std::optional<LocalDeliveryAdmission> post_echo(HumanReplyRoute,
                                                                  channel::ToolEcho);
    [[nodiscard]] LocalDeliveryAdmission present_delta(HumanReplyRoute, std::string text);
    [[nodiscard]] LocalDeliveryAdmission deliver(HumanReplyRoute, std::string request_id,
                                                 channel::HumanFrames frames);
    [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery();
    [[nodiscard]] channel::HubObservation channel_inventory(std::string detail = {}) const;
    [[nodiscard]] channel::TaskDestinations
    task_destinations(bool include_unbound = false) const noexcept;
    [[nodiscard]] LocalDeliveryAdmission task_notice(channel::UserRoute, std::string delivery_id,
                                                     TaskContent content) noexcept;
    [[nodiscard]] LocalDeliveryCode maintenance_notice(channel::UserRoute,
                                                       MaintenanceNoticeDone) noexcept;
    [[nodiscard]] LocalDeliveryCode cache_notice(channel::UserRoute, CacheNoticeProjection,
                                                 CacheNoticeDone) noexcept;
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
using LocalConfigurationInput = std::variant<LocalConfigurationMessage, LocalSocketError,
                                             LocalDeliveryAdmission, LocalDeliveryReceipt>;
class LocalConfigurationSocket final {
    std::unique_ptr<LocalFramedSocket> impl_;

  public:
    explicit LocalConfigurationSocket(uv_loop_t*);
    ~LocalConfigurationSocket();
    LocalConfigurationSocket(LocalConfigurationSocket const&) = delete;
    [[nodiscard]] bool start(std::string root);
    [[nodiscard]] LocalConfigurationInput take();
    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] LocalDeliveryAdmission deliver(HumanReplyRoute, std::string request_id,
                                                 ir::Json response);
    [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery();
    [[nodiscard]] bool output_pending() const noexcept;
    void close_wakeup(std::function<void()>);
    void begin_close() noexcept;
    [[nodiscard]] std::optional<bool> poll_close() noexcept;
    [[nodiscard]] bool close() noexcept;
};
}
