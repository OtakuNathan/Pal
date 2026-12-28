#pragma once
#include <lease/lease.hpp>
#include <concepts>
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
    std::optional<model::FailureKind> model_kind;
    std::optional<model::Extent> submission;
    std::optional<unsigned> http_status;
    std::optional<persistence::Failure> storage;
    std::optional<MemoryCheckpointCode> checkpoint;
    std::optional<history::TableCode> history;
    std::optional<history::Status> cut;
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
  public:
    virtual Reply::Result enqueue(DialogueTextDelivery) noexcept = 0;
    virtual std::optional<ObservationOpening> take_observation(BackgroundInput) noexcept {
        return {};
    }
    virtual OpeningContext take_opening_context(std::string_view, std::string_view) noexcept {
        return {};
    }
    virtual bool compact_pending(std::string_view, std::string_view) const noexcept {
        return false;
    }
    virtual void compact_settled(std::string_view, std::string_view,
                                 DialogueCompactReport) noexcept {}
    virtual void interject(std::string_view, std::string_view, InterjectionAccess) noexcept {}
    virtual void preview(DialogueTextDelivery) noexcept {}
    virtual bool tool_activity(std::string_view, std::string_view) const noexcept {
        return false;
    }
    virtual void tool_echo(std::string_view, std::string_view, channel::ToolEcho) noexcept {}
    [[nodiscard]] virtual bool finish_tool_message(DialogueTextDelivery) noexcept {
        return false;
    }
    virtual void diagnose(DialogueTextDiagnostic) noexcept = 0;
    virtual void settled(DialogueTextSettlement) noexcept {}
    virtual Enqueue stage_compact_proposal(std::string, std::string, CompactProposalDraft,
                                           std::function<void()>) noexcept {
        return Enqueue::invalid;
    }
    virtual Enqueue retry_compact_proposals(std::string, std::string,
                                            std::function<void()>) noexcept {
        return Enqueue::invalid;
    }
    virtual bool maintenance_notice(channel::UserRoute, std::function<void(bool)>) noexcept {
        return false;
    }
    virtual CacheNoticeSubmission cache_notice(channel::UserRoute, CacheNoticeProjection,
                                               std::function<void(bool)>) noexcept {
        return CacheNoticeSubmission::absent;
    }
    virtual CacheNoticeSubmission cache_hot_result(channel::UserRoute, CacheHotResult,
                                                   std::optional<CompactProposalDraft>,
                                                   std::function<void(bool)>) noexcept {
        return CacheNoticeSubmission::absent;
    }
    virtual void quiesce() noexcept {}
    virtual ~DialogueTextSink() = default;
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
    std::function<void(std::optional<DialogueCode>)> settled;
};
using CatalogueControlProgress = std::variant<ResidentControlWork, DialogueControlPublication>;
using CatalogueControlDone =
    std::function<CatalogueControlProgress(CatalogueControlResult, DialogueEpochResult)>;
struct DialogueTextDetach {
    DialogueClose dialogue;
    std::unique_ptr<DialogueTextSink> sink;
    std::optional<DialogueTextDiagnostic> failure;
    // Separate from physical close: a durable control may have published a
    // checkpoint but still require recovery before it is semantically ready.
    std::optional<DialogueCode> unresolved_control;
};
class DialogueTextEffects final : public EffectPort {
    struct Output {
        std::unique_ptr<DialogueTextSink> sink;
        template <class Sink> auto command_port() const {
            return lease::access::make_ro(*static_cast<Sink const*>(sink.get()));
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
                              std::unique_ptr<DialogueTextSink>) noexcept;
    [[nodiscard]] bool attach(uv_loop_s*, std::unique_ptr<DialogueOwner>,
                              std::uint64_t catalogue_generation, std::optional<DialogueTextRecipe>,
                              std::unique_ptr<DialogueTextSink>) noexcept;
    // The owner adopts the exact instance before publishing a single read
    // lineage. Stop all consumers before retiring the detached sink.
    template <std::derived_from<DialogueTextSink> Sink>
    [[nodiscard]] std::optional<lease::access::shared_access<Sink const>>
    attach_sink(uv_loop_s* loop, std::unique_ptr<DialogueOwner> owner, std::uint64_t generation,
                std::optional<DialogueTextRecipe> recipe, std::unique_ptr<Sink> sink) noexcept {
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
    [[nodiscard]] bool bind_tool_port(std::unique_ptr<ToolExecutionPort>);
    bool supports_compaction() const noexcept override;
    Enqueue submit(Effect) noexcept override;
    void cancel_generation(Ticket) noexcept override;
    void stop_latched(Lease) noexcept override;
};
}
