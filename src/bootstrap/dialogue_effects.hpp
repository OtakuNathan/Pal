#pragma once
#include <lease/lease.hpp>
#include "../include/pal_native/port.hpp"
#include "../include/pal_native/transfer.hpp"
#include "human_interjection.hpp"
#include "dialogue.hpp"
#include "tool_execution_port.hpp"
#include "cache_notice_projection.hpp"
#include "model_refresh_values.hpp"
#include "../channel/user_route.hpp"
#include "pal_native/resident.hpp"

namespace pal::native_v1::bootstrap {
// Ordinary human generation uses a recipe from the already initialized
// native model/prompt owner. Catalogue controls never enter this recipe.
struct DialogueTextRecipe {
    model::HostGenerationPolicyQuery policy;
    model::budget::Surface surface;
    model::budget::Limits limits;
    std::vector<prompt::EpochContribution> cold, warm;
    std::uint32_t timeout_ms = 30000;
    bool stream = false;
    std::uint32_t compact_timeout_ms = 30000;
    std::string archive_timezone = "UTC";
    bool memory_proposals = false;
    ir::ToolBatch frozen_tools{};
    bool tools_enabled = false;
    bool persisted_identity = false;
};
struct DialogueTextDelivery {
    std::string binding, message, text;
    std::optional<channel::UserRoute> side_route{};
};
// The channel can retain this diagnostic beyond model SO retirement. No
// provider response, diagnostic-frame pin or DSO-owned allocation crosses.
struct DialogueTextDiagnostic {
    DialogueCode domain;
    FaultKind kind;
    std::string diagnostic;
    std::optional<model::FailureKind> model_kind{};
    std::optional<model::Extent> submission{};
    std::optional<unsigned> http_status{};
    std::optional<persistence::Failure> storage{};
    std::optional<MemoryCheckpointCode> checkpoint{};
    std::optional<history::TableCode> history{};
    std::optional<history::Status> cut{};
};
// Detached evidence excludes diagnostic text, model pins, user input and routing metadata.
struct TurnFaultFacts {
    DialogueCode domain;
    FaultKind kind;
    std::optional<model::FailureKind> model_kind;
    std::optional<model::Extent> submission;
    std::optional<unsigned> http_status;
    std::optional<persistence::Failure> storage;
    std::optional<MemoryCheckpointCode> checkpoint;
    std::optional<history::TableCode> history;
    std::optional<history::Status> cut;
};
struct TurnFailureEvidence {
    MemoryStatus memory;
    ClosePoint checkpoint;
    std::optional<TurnFaultFacts> primary, cleanup, persistence;
    std::optional<model::Extent> submission;
    std::optional<FaultKind> close_fault;
    bool history_accepted{};
};
using TurnFailureObserver = std::function<void(TurnFailureEvidence)>;
// Actual turn closure observation, not an outbox acceptance or provider
// receipt. A channel uses it only to terminate an unanswered route.
struct DialogueTextSettlement {
    std::string binding, message;
    ExitKind kind;
    MemoryStatus memory;
    ClosePoint checkpoint;
    std::optional<CloseDiagnostic> diagnostic;
    // The real domain settlement. Consumed synchronously on this same
    // owner loop; a presentation adapter must not retain its model pins.
    std::optional<DialogueTurn> terminal;
};
// Local acceptance is a separate owner effect, not proof of transmission.
struct OpeningContext {
    std::optional<channel::UserRoute> route;
    std::vector<background::Item> handoffs;
    channel::TaskDestinations destinations{};
};
// A single-use record retained by its source until native admission.
// The reply binding and route never enter the model-facing text.
struct ObservationOpening {
    std::string binding, text;
    std::optional<channel::UserRoute> route;
    channel::TaskDestinations destinations{};
    std::optional<ir::SnapshotRef> capture{};
};
class DialogueTextSink {
    using Self = DialogueTextSink;
    struct Operations {
        Reply::Result (*enqueue)(Self*, DialogueTextDelivery) noexcept;
        std::optional<ObservationOpening> (*take_observation)(Self*, BackgroundInput) noexcept;
        OpeningContext (*take_opening_context)(Self*, std::string_view, std::string_view) noexcept;
        bool (*compact_pending)(Self const*, std::string_view, std::string_view) noexcept;
        void (*compact_settled)(Self*, std::string_view, std::string_view,
                                DialogueCompactReport) noexcept;
        void (*interject)(Self*, std::string_view, std::string_view, InterjectionAccess) noexcept;
        void (*preview)(Self*, DialogueTextDelivery) noexcept;
        bool (*tool_activity)(Self const*, std::string_view, std::string_view) noexcept;
        void (*tool_echo)(Self*, std::string_view, std::string_view, channel::ToolEcho) noexcept;
        bool (*finish_tool_message)(Self*, DialogueTextDelivery) noexcept;
        void (*diagnose)(Self*, DialogueTextDiagnostic) noexcept;
        void (*settled)(Self*, DialogueTextSettlement) noexcept;
        Enqueue (*stage_compact_proposal)(Self*, std::string, std::string, CompactProposalDraft,
                                          std::function<void()>) noexcept;
        Enqueue (*retry_compact_proposals)(Self*, std::string, std::string,
                                           std::function<void()>) noexcept;
        bool (*maintenance_notice)(Self*, channel::UserRoute, std::function<void(bool)>) noexcept;
        CacheNoticeSubmission (*cache_notice)(Self*, channel::UserRoute, CacheNoticeProjection,
                                              std::function<void(bool)>) noexcept;
        CacheNoticeSubmission (*cache_hot_result)(Self*, channel::UserRoute, CacheHotResult,
                                                  std::optional<CompactProposalDraft>,
                                                  std::function<void(bool)>) noexcept;
        void (*quiesce)(Self*) noexcept;
        void (*destroy)(Self*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Instance;
    friend struct port::Release<Self>;
    friend class DialogueTextEffects;
    // attach_sink constructs the exact box in the same image. Only publish
    // the command lease after the owner has accepted this instance.
    template <class Sink> auto commands() const {
        using Box = port::Instance<Self, Sink>;
        if (ops_ != Box::table())
            std::terminate();
        return lease::access::make_ro(*Box::get(this));
    }
    explicit DialogueTextSink(Operations const* ops) noexcept : ops_(ops) {}
    ~DialogueTextSink() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {
            .enqueue = Box::template method<&Impl::enqueue>(),
            .take_observation = Box::template method<&Impl::take_observation>(),
            .take_opening_context = Box::template method<&Impl::take_opening_context>(),
            .compact_pending = Box::template method<&Impl::compact_pending>(),
            .compact_settled = [](Self* self, std::string_view binding, std::string_view message,
                                  DialogueCompactReport report) noexcept -> void {
                static_assert(std::is_same_v<decltype(&Impl::compact_settled),
                                             void (Impl::*)(std::string_view, std::string_view,
                                                            DialogueCompactReport) noexcept>);
                return Box::get(self)->compact_settled(binding, message, transfer::move(report));
            },
            .interject = [](Self* self, std::string_view binding, std::string_view message,
                            InterjectionAccess access) noexcept -> void {
                static_assert(std::is_same_v<decltype(&Impl::interject),
                                             void (Impl::*)(std::string_view, std::string_view,
                                                            InterjectionAccess) noexcept>);
                return Box::get(self)->interject(binding, message, transfer::move(access));
            },
            .preview = Box::template method<&Impl::preview>(),
            .tool_activity = Box::template method<&Impl::tool_activity>(),
            .tool_echo = [](Self* self, std::string_view binding, std::string_view message,
                            channel::ToolEcho echo) noexcept -> void {
                static_assert(std::is_same_v<decltype(&Impl::tool_echo),
                                             void (Impl::*)(std::string_view, std::string_view,
                                                            channel::ToolEcho) noexcept>);
                return Box::get(self)->tool_echo(binding, message, transfer::move(echo));
            },
            .finish_tool_message = Box::template method<&Impl::finish_tool_message>(),
            .diagnose = Box::template method<&Impl::diagnose>(),
            .settled = Box::template method<&Impl::settled>(),
            .stage_compact_proposal = Box::template method<&Impl::stage_compact_proposal>(),
            .retry_compact_proposals = Box::template method<&Impl::retry_compact_proposals>(),
            .maintenance_notice = Box::template method<&Impl::maintenance_notice>(),
            .cache_notice = Box::template method<&Impl::cache_notice>(),
            .cache_hot_result = Box::template method<&Impl::cache_hot_result>(),
            .quiesce = Box::template method<&Impl::quiesce>(),
            .destroy = Box::destroy};
    }

  public:
    DialogueTextSink(DialogueTextSink const&) = delete;
    DialogueTextSink& operator=(DialogueTextSink const&) = delete;
    Reply::Result enqueue(DialogueTextDelivery delivery) noexcept {
        return ops_->enqueue(this, transfer::move(delivery));
    }
    std::optional<ObservationOpening> take_observation(BackgroundInput input) noexcept {
        return ops_->take_observation(this, transfer::move(input));
    }
    OpeningContext take_opening_context(std::string_view binding,
                                        std::string_view message) noexcept {
        return ops_->take_opening_context(this, binding, message);
    }
    bool compact_pending(std::string_view binding, std::string_view message) const noexcept {
        return ops_->compact_pending(this, binding, message);
    }
    void compact_settled(std::string_view binding, std::string_view message,
                         DialogueCompactReport report) noexcept {
        return ops_->compact_settled(this, binding, message, transfer::move(report));
    }
    void interject(std::string_view binding, std::string_view message,
                   InterjectionAccess access) noexcept {
        return ops_->interject(this, binding, message, transfer::move(access));
    }
    void preview(DialogueTextDelivery delivery) noexcept {
        return ops_->preview(this, transfer::move(delivery));
    }
    bool tool_activity(std::string_view binding, std::string_view message) const noexcept {
        return ops_->tool_activity(this, binding, message);
    }
    void tool_echo(std::string_view binding, std::string_view message,
                   channel::ToolEcho echo) noexcept {
        return ops_->tool_echo(this, binding, message, transfer::move(echo));
    }
    [[nodiscard]] bool finish_tool_message(DialogueTextDelivery delivery) noexcept {
        return ops_->finish_tool_message(this, transfer::move(delivery));
    }
    void diagnose(DialogueTextDiagnostic diagnostic) noexcept {
        return ops_->diagnose(this, transfer::move(diagnostic));
    }
    void settled(DialogueTextSettlement value) noexcept {
        return ops_->settled(this, transfer::move(value));
    }
    Enqueue stage_compact_proposal(std::string binding, std::string message,
                                   CompactProposalDraft draft,
                                   std::function<void()> done) noexcept {
        return ops_->stage_compact_proposal(this, transfer::move(binding), transfer::move(message),
                                            transfer::move(draft), transfer::move(done));
    }
    Enqueue retry_compact_proposals(std::string binding, std::string message,
                                    std::function<void()> done) noexcept {
        return ops_->retry_compact_proposals(this, transfer::move(binding), transfer::move(message),
                                             transfer::move(done));
    }
    bool maintenance_notice(channel::UserRoute route, std::function<void(bool)> done) noexcept {
        return ops_->maintenance_notice(this, transfer::move(route), transfer::move(done));
    }
    CacheNoticeSubmission cache_notice(channel::UserRoute route, CacheNoticeProjection notice,
                                       std::function<void(bool)> done) noexcept {
        return ops_->cache_notice(this, transfer::move(route), transfer::move(notice),
                                  transfer::move(done));
    }
    CacheNoticeSubmission cache_hot_result(channel::UserRoute route, CacheHotResult result,
                                           std::optional<CompactProposalDraft> draft,
                                           std::function<void(bool)> done) noexcept {
        return ops_->cache_hot_result(this, transfer::move(route), transfer::move(result),
                                      transfer::move(draft), transfer::move(done));
    }
    void quiesce() noexcept {
        return ops_->quiesce(this);
    }
};
// A side question is a separate, read-only native text transaction.
// Its actual terminal value is consumed synchronously on the owner lane.
struct DialogueSideNoModel {};
using DialogueSideReceipt = std::variant<DialogueStep, Fault, DialogueSideNoModel>;
// Resident-only receipts. The binding and model-owned response never cross the plugin boundary.
using TextCaptureResult = std::variant<model::HostTextEndpointReceipt, DialogueFault, Fault>;
using TextCaptureDone = std::function<void(TextCaptureResult)>;
// Owned values only. No replay, provider payload, reasoning or model image pin.
struct TextMeasurement {
    bool ready;
    std::uint64_t estimated_input_tokens;
};
struct TextCompletion {
    std::string text;
    ir::Finish finish;
    std::int64_t input_tokens, output_tokens;
    double cost;
};
struct TextFailure {
    model::Extent submission;
    std::optional<DialogueTextDiagnostic> primary{}, cleanup{}, persistence{};
    std::optional<model::HostCatalogCode> catalogue{};
    std::optional<model::policy::Code> policy{};
    std::optional<model::budget::Code> budget{};
    std::optional<model::usage::Code> accounting{};
    bool cancelled = false, outstanding = false;
};
using TextRunResult = std::variant<TextMeasurement, TextCompletion, TextFailure, Fault>;
using TextRunDone = std::function<void(TextRunResult)>;
using DialogueSideDone = std::function<void(DialogueSideReceipt)>;
// The common Resident drives each effect on its actual FF/libuv owner.
// An already restored/configured owner is transferred on that same loop.
// No Python effect bridge, second reducer, implicit tool route or fallback.
// Closed native human model-control surface, not a general domain port.
// A single admitted local control may continue across several exact
// owner receipts (route, advice, confirmation, recipe binding).
using CatalogueControlInput =
    std::variant<model::HostCatalogueViewQuery, model::HostCatalogueEffortRead,
                 model::HostCatalogueEffortCommit, model::HostCatalogueRouteQuery,
                 DialogueSwitchRequest, DialogueConfirmSelection, DialogueCatalogueRefreshRequest,
                 model::cache_configuration::Command>;
// The profile belongs to the retained Identity owner. The common loop
// merely starts the reserved continuation and observes its exact wake.
struct IdentityPromptRead {};
struct IdentityPromptWait {
    std::uint64_t sequence;
    int fd;
    bool operator==(IdentityPromptWait other) const noexcept {
        return sequence == other.sequence && fd == other.fd;
    }
};
struct IdentityPromptWake {
    IdentityPromptWait wait;
    int system = 0;
};
using AutoProfileInput = std::variant<IdentityPromptRead, IdentityPromptWake>;
using AutoProfileResult =
    std::variant<std::vector<prompt::EpochContribution>, IdentityPromptWait, DialogueFault>;
using AutoProfilePort = std::function<AutoProfileResult(AutoProfileInput)>;
struct ResetOfferRequest {
    bool fresh;
    bool clear_personal = false;
};
struct ResetDiscardRequest {};
struct ResetOfferObserved {
    std::variant<DialogueResetOffer, DialogueFault> value;
};
struct ResetDiscarded {
    std::optional<DialogueFault> failure;
};
struct ResetAdmissionRefused {
    DialogueFault failure;
};
using ResidentControlWork =
    std::variant<CatalogueControlInput, DialogueCompactInput, IdentityPromptRead,
                 IdentityPromptWait, ResetOfferRequest, ResetDiscardRequest, DialogueResetInput,
                 RefreshSourceReadRequest, model::PaidHeartbeat>;
using CatalogueControlResult =
    std::variant<DialogueStep, Fault, IdentityPromptRead, IdentityPromptWake, ResetOfferObserved,
                 ResetDiscarded, ResetAdmissionRefused, RefreshSourceObserved>;
using DialogueEpochResult = std::variant<prompt::EpochObservation, DialogueFault>;
struct KeepDialogueRecipe {};
struct DropDialogueRecipe {};
struct NoSelectedDialogueRecipe {};
struct UnresolvedDialogueRecipe {
    DialogueCode code;
};
using DialogueRecipeChange =
    std::variant<KeepDialogueRecipe, DialogueTextRecipe, DropDialogueRecipe,
                 NoSelectedDialogueRecipe, UnresolvedDialogueRecipe>;
struct DialogueControlPublication {
    DialogueRecipeChange recipe;
    // Only an actual admitted catalogue commit can advance this fence.
    std::optional<std::uint64_t> catalogue_generation;
    // Detached channel presentation is published only after the owner
    // has actually applied this recipe/generation fence.
    std::function<void(std::optional<DialogueCode>)> settled{};
};
using CatalogueControlProgress = std::variant<ResidentControlWork, DialogueControlPublication>;
using CatalogueControlDone =
    std::function<CatalogueControlProgress(CatalogueControlResult, DialogueEpochResult)>;
struct DialogueTextDetach {
    DialogueClose dialogue;
    port::Owner<DialogueTextSink> sink;
    std::optional<DialogueTextDiagnostic> failure{};
    // Separate from physical close: a durable control may have published a
    // checkpoint but still require recovery before it is semantically ready.
    std::optional<DialogueCode> unresolved_control{};
};
class DialogueTextEffects final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, DialogueTextEffects> effects_slot_{
        this};

  public:
    [[nodiscard]] auto bind_effects() {
        return effects_slot_.bind_effects();
    }
    bool requires_persistence() const noexcept {
        return true;
    }

  private:
    struct Output {
        port::Owner<DialogueTextSink> sink;
        template <class Sink> auto command_port() const {
            return sink->commands<Sink>();
        }
    };
    [[nodiscard]] lease::access::shared_access<Output const> output() const;

    class Impl;
    std::unique_ptr<Impl> impl_;

  public:
    DialogueTextEffects();
    ~DialogueTextEffects();
    DialogueTextEffects(DialogueTextEffects const&) = delete;
    [[nodiscard]] bool attach(uv_loop_s*, std::unique_ptr<DialogueOwner>, DialogueTextRecipe,
                              port::Owner<DialogueTextSink>) noexcept;
    [[nodiscard]] bool attach(uv_loop_s*, std::unique_ptr<DialogueOwner>,
                              std::uint64_t catalogue_generation, std::optional<DialogueTextRecipe>,
                              port::Owner<DialogueTextSink>) noexcept;
    // The owner adopts the exact instance before publishing a single read
    // lineage. Stop all consumers before retiring the detached sink.
    template <class Sink>
    [[nodiscard]] std::optional<lease::access::shared_access<Sink const>>
    attach_sink(uv_loop_s* loop, std::unique_ptr<DialogueOwner> owner, std::uint64_t generation,
                std::optional<DialogueTextRecipe> recipe) noexcept {
        auto sink = port::create<DialogueTextSink, Sink>();
        if (!attach(loop, transfer::move(owner), generation, transfer::move(recipe),
                    transfer::move(sink)))
            return {};
        return output()->command_port<Sink>();
    }
    [[nodiscard]] Enqueue catalogue(ResidentControlWork, CatalogueControlDone) noexcept;
    [[nodiscard]] Enqueue
        cancel_paid(model::PaidHeartbeatCancel,
                    std::function<void(std::optional<model::PaidHeartbeatCancelReceipt>)>) noexcept;
    [[nodiscard]] DialogueHotCancel cancel_hot_compact(model::budget::PaidHotCompact) noexcept;
    [[nodiscard]] bool retire_reset_offer() noexcept;
    [[nodiscard]] std::optional<bool> prompt_log(std::optional<bool>) noexcept;
    [[nodiscard]] Enqueue capture_text_endpoint(model::HostTextEndpointQuery,
                                                TextCaptureDone) noexcept;
    [[nodiscard]] Enqueue isolated_text(IsolatedText, TextOperation, TextRunDone) noexcept;
    [[nodiscard]] Enqueue begin_side(DialogueTextDelivery, DialogueSideDone) noexcept;
    [[nodiscard]] bool stop_side(std::string binding, std::string message) noexcept;
    [[nodiscard]] history::TableFrozenSpan diagnostic_history() const;
    [[nodiscard]] std::variant<DialogueStatus, DialogueFault> status() const;
    [[nodiscard]] std::optional<channel::UserRoute> invocation_route(std::string turn) const;
    void fire_core_event(std::string, ir::Json);
    std::uint64_t subscribe_core_events(std::function<bool(std::string)>);
    void unsubscribe_core_events(std::uint64_t);
    [[nodiscard]] bool bind_failure_observer(TurnFailureObserver);
    [[nodiscard]] std::variant<ModelObservation, DialogueFault> inspect_model() const;
    // Stop ingress first and defer physical detach until an admitted
    // catalogue receipt has been joined, even during Resident shutdown.
    bool maintenance_notice(channel::UserRoute, std::function<void(bool)>) noexcept;
    CacheNoticeSubmission cache_notice(channel::UserRoute, CacheNoticeProjection,
                                       std::function<void(bool)>) noexcept;
    CacheNoticeSubmission cache_hot_result(channel::UserRoute, CacheHotResult,
                                           std::optional<CompactProposalDraft>,
                                           std::function<void(bool)>) noexcept;
    void quiesce(std::function<void()> joined) noexcept;
    [[nodiscard]] DialogueTextDetach detach_sink() noexcept;
    [[nodiscard]] DialogueClose detach() noexcept;
    [[nodiscard]] bool bind_auto_profile(AutoProfilePort);
    [[nodiscard]] prompt::ToolGuidance tool_guidance() const;
    [[nodiscard]] bool bind_tool_port(port::Owner<ToolExecutionPort>);
    bool supports_compaction() const noexcept;
    Enqueue submit(Effect) noexcept;
    void cancel_generation(Ticket) noexcept;
    void stop_latched(Lease) noexcept;
};
}
