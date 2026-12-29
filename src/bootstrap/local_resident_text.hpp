#pragma once
#include "../channel/auth_change.hpp"
#include "dialogue_effects.hpp"
#include "local_socket.hpp"
#include "../channel/active_message.hpp"
#include "task_event.hpp"
#include "../control/command_lexer.hpp"

namespace pal::native_v1::bootstrap {
struct LocalResidentChannelReport {
    bool closed = false;
    bool listener_failed = false, cleanup_complete = false;
    std::optional<LocalHubFailure> failure;
    int system = 0;
    std::uint64_t observation_failed = 0, observation_completed = 0;
    std::uint64_t offered = 0, outbox_accepted = 0, delivered = 0, delivery_failed = 0;
    std::uint64_t echo_accepted = 0, echo_refused = 0, echo_duplicates = 0;
    std::uint64_t preview_accepted = 0, preview_delivered = 0, preview_failed = 0,
                  preview_refused = 0;
    bool configuration_closed = false, configuration_failure = false;
    std::uint64_t configuration_accepted = 0, configuration_delivered = 0, configuration_failed = 0;
    std::uint64_t route_writes = 0, route_committed = 0, route_write_failed = 0;
    std::uint64_t proposal_stage_failed = 0, proposal_stage_retried = 0;
};
// Actual private AF_UNIX human transport on the common Resident loop.
// The socket owns exact reply routing; the model receives only text.
struct CatalogueResponse {
    channel::HumanFrames frames;
    std::optional<CompactProposalDraft> proposal;
};
using LocalCatalogueDone = std::function<void(CatalogueResponse)>;
using LocalCataloguePort = std::function<Enqueue(HumanLine, LocalCatalogueDone)>;
struct ReviewAction {
    std::string revision, decision, candidate, field;
    bool input_required = false;
    std::optional<std::string> input{};
};
struct ReviewRequest {
    std::string batch;
    std::optional<ReviewAction> action;
    bool interactive = false;
    std::optional<std::variant<CompactProposalDraft, TaskProposal>> stage{};
};
struct ReviewBinding {
    std::string batch;
    std::vector<std::pair<std::string, ReviewAction>> actions;
};
struct ReviewResponse {
    channel::HumanFrames frames;
    std::optional<ReviewBinding> binding;
    bool ok = false;
};
using LocalReviewDone = std::function<void(ReviewResponse)>;
using LocalReviewPort = std::function<Enqueue(ReviewRequest, channel::UserRoute, LocalReviewDone)>;
using LocalPluginControl =
    std::function<Enqueue(PluginControlInput, std::string, PluginControlDone)>;
using LocalControlResolver = std::function<HumanControlPlan(std::string)>;
using LocalPanelResult = std::variant<HumanControlPlan, channel::HumanFrames>;
using LocalPanelView = std::function<channel::HumanFrames()>;
using LocalPanelResolver = std::function<LocalPanelResult(HumanMenuChoice, std::uint64_t)>;
using LocalHumanBoundary = std::function<bool(std::uint64_t)>;
struct LocalStatusFacts {
    bool running, finalizing, control;
    std::size_t queued;
    bool memory_maintenance = false;
};
using LocalStatusPort = std::function<channel::HumanFrames(LocalStatusFacts)>;
// Only the unanswered-route settlement takes this path. Consume the
// actual domain receipt into detached frames; never invent Reply success.
using LocalTurnSettlementRender = std::function<channel::HumanFrames(DialogueTurn, std::string)>;
// Terminal rendering is synchronous: it consumes the exact accepted
// preview prefix and returns detached wire frames, not a provider pin.
// The configuration adapter owns only local route identity and typed
// requests; the retained host/actual domain owns the operation.
using LocalConfigurationDone = std::function<void(ir::Json, std::function<void(bool)>)>;
using LocalConfigurationPort =
    std::function<Enqueue(ConfigurationQuery, std::optional<model::cache_configuration::Patch>,
                          std::optional<memory::index_refresh::Request>,
                          std::optional<memory::l3_inventory::SwapStatusQuery>,
                          std::optional<ProviderLifecycleRequest>, bool, LocalConfigurationDone)>;
using LocalSideRender = std::function<channel::HumanFrames(std::string)>;
using LocalSideDone = std::function<void(LocalSideRender)>;
struct LocalSidePort {
    std::function<Enqueue(DialogueTextDelivery, LocalSideDone)> begin;
    std::function<bool(std::string, std::string)> interrupt;
};
struct LocalCacheReminderPort {
    std::function<void(bool, bool)> pump;
    std::function<bool()> observing, stopping;
    std::function<void()> activity;
    std::function<void(channel::UserRoute, std::string, bool)> settled;
    std::function<Enqueue(HumanInteractionSelection, channel::UserRoute, std::uint64_t,
                          LocalCatalogueDone)>
        select;
};
// A peek reserves no data. Only the admitted owner can redeem the exact record.
using ObservationClaim = std::function<std::optional<ObservationOpening>()>;
using LocalObservationSource = std::function<ObservationClaim()>;
enum class AttachmentFailure { inactive, missing, invalid, io, crypto, changed, worker };
using PreparedAttachment = std::variant<TaskAttachment, AttachmentFailure>;
struct PreferenceReceipt {
    bool saved, changed, uncertain;
    int system;
    std::optional<channel::AuthUndo> undo{};
};
using PreferenceDone = std::function<void(PreferenceReceipt)>;
using AttachmentReady = std::function<void(PreparedAttachment)>;
class LocalResidentTextChannel final {
    class Impl;
    std::unique_ptr<Impl> impl_;

  public:
    [[nodiscard]] int bind_tool_observations(port::Owner<TaskEventSource>) const noexcept;
    void wake_observations() const noexcept;
    void bind_observations(BackgroundIngress, LocalObservationSource) const;
    std::optional<ObservationOpening> take_observation(BackgroundInput) noexcept;
    LocalResidentTextChannel();
    ~LocalResidentTextChannel();
    LocalResidentTextChannel(LocalResidentTextChannel const&) = delete;
    // A single registration. Draining the last immediate route retires
    // this whole set, including the optional panel hooks.
    struct ControlPorts {
        LocalCataloguePort catalogue;
        LocalReviewPort review;
        LocalControlResolver classify;
        LocalHumanBoundary retire_advice;
        LocalStatusPort status;
        LocalSidePort side_port;
        LocalConfigurationPort configuration_port;
        LocalTurnSettlementRender terminal_render;
        LocalPanelResolver panel;
        LocalPanelView panel_view;
        [[nodiscard]] bool connected() const noexcept {
            return catalogue && review && classify && retire_advice && status && side_port.begin &&
                   side_port.interrupt && configuration_port && terminal_render;
        }
    };
    [[nodiscard]] bool start(uv_loop_s*, std::string root, channel::ConfiguredChannelPlan,
                             channel::HubDirectoryAccess, HumanLoopIngress, ControlPorts,
                             ExternalChannelFactory, LocalCacheReminderPort) const noexcept;
    // A null source requests withdrawal at the route publication boundary.
    void prepare_attachment(std::string turn, TaskAttachment, AttachmentReady) const;
    [[nodiscard]] LocalDeliveryCode send_attachment(std::string turn, std::string id,
                                                    TaskAttachment) const;
    [[nodiscard]] channel::MessageAdmission send_message(channel::ActiveMessage) const;
    [[nodiscard]] channel::HubObservation channel_inventory(std::string detail) const;
    [[nodiscard]] channel::HubObservation channel_inventory() const {
        return channel_inventory({});
    }

    [[nodiscard]] channel::TaskDestinations task_destinations() const noexcept;
    void bind_plugin_control(LocalPluginControl) const;
    void change_provider(std::string, ToolPluginAction, PluginChangeDone) const;
    [[nodiscard]] std::string auth_fields(std::string) const;
    void change_endpoint(std::string, ToolPluginAction, PluginChangeDone) const;
    void save_auth(std::string, std::string, channel::AuthChange, PreferenceDone) const;
    void save_endpoint(std::string, std::string, ToolPluginAction, PreferenceDone) const;
    [[nodiscard]] bool refresh_menu(channel::CommandMenu) const noexcept;
    [[nodiscard]] int change_events(port::Owner<TaskEventSource>) const noexcept;
    Reply::Result enqueue(DialogueTextDelivery) noexcept;
    OpeningContext take_opening_context(std::string_view, std::string_view) noexcept;
    bool compact_pending(std::string_view, std::string_view) const noexcept;
    void compact_settled(std::string_view, std::string_view, DialogueCompactReport) noexcept;
    void interject(std::string_view, std::string_view, InterjectionAccess) noexcept;
    void preview(DialogueTextDelivery) noexcept;
    bool tool_activity(std::string_view, std::string_view) const noexcept;
    void tool_echo(std::string_view, std::string_view, channel::ToolEcho) noexcept;
    bool finish_tool_message(DialogueTextDelivery) noexcept;
    void diagnose(DialogueTextDiagnostic) noexcept;
    void settled(DialogueTextSettlement) noexcept;
    Enqueue stage_compact_proposal(std::string binding, std::string message, CompactProposalDraft,
                                   std::function<void()>) noexcept;
    Enqueue retry_compact_proposals(std::string binding, std::string message,
                                    std::function<void()>) noexcept;
    bool maintenance_notice(channel::UserRoute, std::function<void(bool)>) noexcept;
    CacheNoticeSubmission cache_notice(channel::UserRoute, CacheNoticeProjection,
                                       std::function<void(bool)>) noexcept;
    CacheNoticeSubmission cache_hot_result(channel::UserRoute, CacheHotResult,
                                           std::optional<CompactProposalDraft>,
                                           std::function<void(bool)>) noexcept;
    void quiesce() noexcept;
    // Called on the owner loop. Physical outbox receipts and socket
    // retirement drain asynchronously; the channel outlives loop join.
    void begin_shutdown(std::function<void(LocalResidentChannelReport)>) const noexcept;
    void begin_shutdown() noexcept {
        return begin_shutdown({});
    }

    [[nodiscard]] LocalResidentChannelReport report() const;
};
}
