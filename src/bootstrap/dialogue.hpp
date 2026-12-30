#pragma once
#include "../execution/observation_receipt.hpp"
#include "tool_transform.hpp"
#include "../channel/tool_echo.hpp"
#include "../model/inspection.hpp"
#include "../model/cache_policy_observation.hpp"
#include "memory_checkpoint.hpp"
#include "cache_hot_cancel.hpp"
#include "passive_checkpoint_modules.hpp"
#include "../prompt/epoch.hpp"
#include "../prompt/compact_projection.hpp"
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::bootstrap {
// Physical model and dialogue ownership faults.
enum class DialogueCode {
    wrong_owner,
    busy,
    stale,
    invalid,
    exhausted,
    invariant,
    model,
    storage,
    history,
    prompt,
    recovery,
    reference_owner,
    active_history,
    unsupported_response,
    settings_unobserved,
    advice_required,
    module_state,
    usage
};
struct RecoveryEvidence {
    ColdRestoreCode code;
    std::uint64_t sequence;
    persistence::Failure journal;
    persistence::manifest::RecoveryCode manifest;
    persistence::memory_metadata::Code metadata;
    history::TableOutcome history;
    history::Status cut;
    // The actual manifest admission receipt survives the outer restore
    // refusal. Only safe module inventory facts are rendered, never payload.
    persistence::manifest::Receipt manifest_detail;
};
using DialogueEvidence =
    std::variant<std::monostate, model::HostInit, model::PollStatus, model::Failure,
                 model::MountReply, model::HostCataloguePrepared, model::RegistryJoin,
                 MemoryCheckpointAdmission, persistence::Failure, history::TableOutcome,
                 prompt::EpochFailure, RecoveryEvidence, PrefixPromotion,
                 model::HostCatalogueBindingReceipt, MemoryArchiveReconcileJoin, PassiveModuleFault,
                 model::usage::Code>;
struct DialogueFault {
    DialogueCode code;
    DialogueEvidence evidence{};
};
enum class DialogueOperation {
    restore,
    restore_reconcile,
    prepare,
    open,
    observe,
    join,
    save,
    control,
    compact_binding,
    compact_prepare,
    compact_open,
    compact_observe,
    compact_join,
    opaque_drive,
    opaque_observe,
    opaque_join,
    opaque_finish,
    compact_archive,
    compact_save,
    compact_reconcile,
    handoff_check,
    handoff_advice,
    handoff_select,
    reset_offer,
    reset_commit,
    submit_generation,
    accept_draft,
    record_tool,
    close_record,
    preflight,
    save_opening,
    save_round,
    round_flush,
    restore_save,
    auto_compact,
    count_open,
    count_observe,
    count_join,
    paid_heartbeat,
    retire_cache
};
struct DialogueTicket {
    std::uint64_t session{}, sequence{};
    DialogueOperation operation{};
    friend bool operator==(DialogueTicket, DialogueTicket) = default;
};
struct DialogueWait {
    DialogueTicket ticket;
    int fd = -1;
    std::optional<model::TextDelta> delta{};
};
struct DialogueCheckpoint {
    std::uint64_t sequence;
    bool changed;
};
struct DialogueRoundQueued {};
using DialoguePersistencePoint =
    std::variant<DialogueCheckpoint, DialogueRoundQueued, DialogueFault>;
using DialogueOpeningPoint = DialoguePersistencePoint;
// The actual opening record has been published, but no preparation or
// generation was submitted. The same owner consumes this exact receipt.
struct DialogueOpened {
    DialogueTicket ticket;
    // Only an actual joined save or local admission failure supplies a point.
    std::optional<DialogueOpeningPoint> point{};
};
// Completed read-only preparation of an ordinary human round. It is not
// an FF wait, a provider submission, or a transferable model capability.
// Only the same owner's explicit submit() consumes this exact receipt.
struct DialoguePrepared {
    DialogueTicket ticket;
};
struct DialogueNeedsCompact {
    DialogueTicket ticket;
    std::uint64_t target, reserved;
};
// Joined response, still private to the round owner.
struct DialogueDraft {
    DialogueTicket ticket;
};
// Accepted assistant response containing authorized tool calls.
// Execution authority begins only after L1 publication succeeds.
struct DialogueAcceptedBatch {
    DialogueTicket ticket;
    std::uint64_t batch = 0;
    ir::ResponseRef accepted;
    std::vector<ir::ToolCallLocator> calls;
    bool prompt_debug = false;
};
// Exact receipt after publishing one ordered ToolResult to active L1.
struct DialogueToolRecorded {
    DialogueTicket ticket;
    std::size_t remaining = 0;
    std::size_t position = 0;
};
// The ordinary record needs explicit closure. An accepted response
// is an owning receipt of RAM publication, not durable checkpoint proof.
struct DialogueCloseReady {
    DialogueTicket ticket;
    ir::ResponseRef accepted;
    // A round point is distinct from eventual closed-record persistence.
    std::optional<DialoguePersistencePoint> round_point{};
    std::optional<DialogueFault> failure{}, cleanup{};
    model::Extent extent = model::Extent::not_submitted;
    bool cancelled = false;
    bool prompt_debug = false; // snapshot of this admitted turn, not the live setting
    bool batch_round = false;  // true after sealing a completed tool batch ready for next round
};
// Read-only observation of the actual owner; no lifecycle transition or
// generation admission. Queue occupancy belongs to the human adapter.
struct DialogueStatus {
    std::string activity;
    std::uint64_t active_turns;
    std::optional<std::string> endpoint, effort;
    std::optional<std::size_t> queued_messages;
    std::optional<model::usage::Snapshot> usage;
    std::size_t pending_snapshot_retirements{};
    std::optional<CheckpointObservation> history{};
    std::optional<std::string> history_timezone{};
    std::optional<std::size_t> l1_count{};
    std::optional<std::string> active_model{};
    std::optional<std::uint64_t> context_window{};
    std::optional<model::cache_status::Observation> prompt_cache_policy{};
};
using ModelObservation = model::inspection::Observation;
[[nodiscard]] std::optional<std::string> dialogue_timestamp();
struct DialogueStarted {
    std::uint64_t sequence;
    bool restored;
    std::optional<MemoryArchiveReconcileJoin> reconciliation{};
    std::size_t interrupted_turns = 0;
};
struct DialogueTurn {
    std::string turn;
    model::Extent extent = model::Extent::not_submitted;
    bool cancelled = false;
    bool memory_closed = false;
    ir::ResponseRef response{};
    std::optional<DialogueFault> failure{}, cleanup{}, persistence{};
    std::optional<DialogueCheckpoint> checkpoint{};
    std::optional<model::Joined> joined{};
    std::optional<model::HostNumber> outstanding_stream{};
    std::optional<model::usage::Code> accounting_failure{};
    bool transient = false;
    // Actual assistant RAM publication, independently of closure/save.
    bool history_accepted = false;
    bool history_opened = false;
    model::PromptDebugCode debug_failure = model::PromptDebugCode::not_requested;
    std::optional<std::uint64_t> measured_input{};
    std::optional<DialogueTicket> side_batch{};
    std::vector<ir::ToolCallLocator> side_calls{};
};
// The user names a committed target. Advice carries no access descriptor,
// provider submission or setting-write authority.
struct DialogueSwitchRequest {
    std::string endpoint, level, digest;
    std::uint64_t generation;
    model::policy::Request policy;
    model::budget::Surface surface;
    model::budget::Limits limits;
    std::optional<ir::MessageBatch> fixed_if_cold;
};
struct DialogueHandoffOptions {
    std::string run, timezone;
    std::uint32_t timeout_ms;
    // Read only upon explicit compact confirmation. The detached next
    // preamble is for post-compact advice, never the source projection.
    std::optional<std::vector<prompt::EpochContribution>> next_authors{};
    bool memory_proposals = false;
    ir::ToolBatch frozen_tools{};
    std::string tool_choice = "none";
};
struct DialogueConfirmSelection {
    DialogueTicket advice;
    std::string timestamp;
    std::optional<DialogueHandoffOptions> handoff{};
};
struct DialogueCatalogueRefreshRequest {
    model::HostPersistedCatalogueQuery candidate;
};
using DialogueControlInput =
    std::variant<model::settings::Configure, model::HostCatalogueSettingsQuery,
                 model::HostCatalogueViewQuery, model::HostCatalogueRouteQuery,
                 model::HostCatalogueEffortRead, model::HostCatalogueEffortCommit,
                 DialogueSwitchRequest, DialogueConfirmSelection, DialogueCatalogueRefreshRequest,
                 model::cache_configuration::Command>;
// Detached display facts from the exact pending assessment request, not
// a permit, new setting or provider-specific model descriptor.
struct DialogueAdviceTarget {
    std::string endpoint, level;
};
struct DialogueControlReceipt {
    DialogueTicket ticket;
    model::ModelControlResult value;
    bool confirmable = false;
    std::optional<DialogueFault> confirmation_refusal;
    bool compact_confirmable = false;
    std::optional<DialogueAdviceTarget> target{};
};
// One human-selected semantic checkpoint request, preserving the resident's
// frozen prefix/tool surface for cache reuse without executing any tool calls.
struct DialogueCompactInput {
    std::string run, timestamp, timezone;
    std::uint64_t generation;
    model::policy::Request policy;
    model::budget::Limits limits;
    std::uint32_t timeout_ms;
    std::optional<std::vector<prompt::EpochContribution>> next_authors{};
    bool memory_proposals = false;
    std::optional<model::budget::PaidHotCompact> hot_compact{};
    ir::ToolBatch frozen_tools{};
    std::string tool_choice = "none";
};
struct DialogueCompactReport {
    std::string run;
    model::Extent extent = model::Extent::not_submitted;
    bool ready = false, installed = false, cancelled = false;
    std::optional<DialogueFault> failure{}, cleanup{};
    std::optional<history::Status> run_closure{};
    std::optional<model::Joined> joined{};
    std::optional<model::HostNumber> outstanding_stream{};
    std::optional<CompactCandidateFailure> candidate_failure{};
    std::optional<model::compact::Step> opaque_refusal{};
    std::optional<model::budget::Reply> opaque_budget{};
    std::optional<model::compact::FailureDisposition> opaque_settlement{};
    std::optional<model::compact::AttemptId> outstanding_attempt{};
    unsigned opaque_joins = 0;
    std::optional<MemoryArchiveJoin> stage{};
    std::optional<MemoryCompactInstall> install{};
    std::optional<MemorySaveJoin> checkpoint{};
    std::optional<MemoryArchiveReconcileJoin> reconciliation{};
    std::optional<model::usage::Code> accounting_failure{};
    model::PromptDebugCode debug_failure = model::PromptDebugCode::not_requested;
    std::optional<CompactProposalDraft> proposal{};
    std::size_t proposal_diagnostics = 0;
};
struct DialogueHandoffReport {
    bool ready = false;
    std::optional<DialogueCompactReport> compact;
    std::optional<model::HostCatalogueSwitchReceipt> reassessment;
    std::optional<model::HostSelectionReceipt> selection;
    std::optional<DialogueFault> failure;
};
// One-use human reset advice, bound to the current durable observation.
struct DialogueResetOffer {
    DialogueTicket ticket;
    std::uint64_t sequence;
    bool clear_personal = false;
};
struct DialogueResetInput {
    DialogueTicket offer;
    std::string operation, timezone;
    bool clear_personal = false;
};
struct DialogueResetReport {
    bool ready = false, published = false, already_empty = false;
    std::optional<std::uint64_t> checkpoint;
    std::optional<DialogueFault> failure{};
    std::optional<persistence::ResetStorageReceipt> storage{};
    std::size_t pending_snapshot_retirements{};
    bool personal_cleared = false;
};
struct DialogueActiveCompact {
    DialogueCompactReport report;
    std::variant<DialogueOpened, DialogueCloseReady, DialogueTurn, DialogueFault> next;
};
using DialogueStep =
    std::variant<DialogueWait, DialogueStarted, DialogueTurn, DialogueFault, DialogueControlReceipt,
                 DialogueCompactReport, DialogueHandoffReport, DialogueResetReport,
                 DialoguePrepared, DialogueDraft, DialogueAcceptedBatch, DialogueToolRecorded,
                 DialogueCloseReady, DialogueOpened, DialogueNeedsCompact, DialogueActiveCompact,
                 model::PaidHeartbeatReceipt>;
struct ToolCaptureTaken {
    model::PollStatus status;
    std::optional<model::HostTextEndpointReceipt> receipt{};
};
struct DialoguePaidCancelTaken {
    model::PollStatus status;
    std::optional<model::PaidHeartbeatCancelReceipt> receipt{};
};
// Detached text only. No history, tool, interactive selection or cache authority.
struct IsolatedText {
    std::string id, scope, system, user;
    model::replay::CatalogBinding binding;
    std::uint64_t output;
    std::optional<ir::Thinking> effort;
    std::uint32_t timeout_ms;
};
enum class TextOperation { measure, generate };
enum class DialogueSource { human, observation };
struct DialogueInput {
    std::string turn, message, text, timestamp, response_id, boundary;
    prompt::EpochObservation epoch;
    std::vector<prompt::EpochContribution> contributions;
    prompt::RuntimePlacement reminders = prompt::RuntimePlacement::history;
    model::HostGenerationPolicyQuery policy;
    model::budget::Surface surface;
    model::budget::Limits limits;
    std::uint32_t timeout_ms = 30000;
    bool stream = false;
    bool transient = false;
    bool automatic_compact = false;
    std::optional<history::HumanBody> human_body{};
    ir::ToolBatch frozen_tools{};
    bool tools_enabled = false;
    std::vector<background::Item> handoffs{};
    DialogueSource source = DialogueSource::human;
    execution::ObservationCapture observation_capture{};
};
struct DialogueClarification {
    std::string message, text, timestamp;
    bool observation = false;
    execution::ObservationCapture capture{};
};
struct DialogueClarified {
    bool changed;
};
enum class DialogueCloseIntent { completed, interrupted, aborted };
struct DialogueClose {
    bool closed = false;
    std::optional<DialogueFault> failure;
};

// One uniquely owned, native resident-affine Memory/Prompt/Model graph.
// Only typed receipt values cross the FF lanes. The embedding loop watches
// the returned fd and joins the exact ticket; no busy waiting or Python
// service/reconstructed request is involved. Cold configuration and final
// host shutdown are separate from the asynchronous turn path.
class DialogueOwner final {
    class Impl;
    std::unique_ptr<Impl> impl_;

  public:
    DialogueOwner(std::string root, persistence::Key key, ColdRestoreInput descriptors,
                  unsigned model_capacity);
    ~DialogueOwner();
    DialogueOwner(DialogueOwner const&) = delete;
    DialogueOwner& operator=(DialogueOwner const&) = delete;
    [[nodiscard]] history::TableFrozenSpan diagnostic_history() const;
    [[nodiscard]] std::variant<DialogueStatus, DialogueFault> status() const;
    [[nodiscard]] std::variant<ModelObservation, DialogueFault>
    inspect_model(std::uint64_t generation) const;
    [[nodiscard]] DialogueStep start();
    [[nodiscard]] std::variant<model::HostCatalogReceipt, DialogueFault>
        configure(model::HostCatalogUpdate);
    [[nodiscard]] std::variant<model::HostPersistedCatalogueReceipt, DialogueFault>
        configure_persisted(model::HostPersistedCatalogueQuery);
    [[nodiscard]] std::variant<model::CloseResult, DialogueFault>
        configure_secret_store(security::SecretStoreSetup);
    [[nodiscard]] std::variant<prompt::EpochObservation, DialogueFault> epoch();
    [[nodiscard]] std::variant<prompt::EpochObservation, DialogueFault> side_epoch();
    [[nodiscard]] DialogueStep begin(DialogueInput);
    [[nodiscard]] DialogueStep resume_side(DialogueTicket, std::vector<ir::AuthoredToolResult>,
                                           bool cancel);
    [[nodiscard]] DialogueStep capture_text_endpoint(model::HostTextEndpointQuery);
    [[nodiscard]] DialogueStep isolated_text(IsolatedText, TextOperation);
    [[nodiscard]] DialogueStep transform(DialogueTicket, std::string call_id, ToolTransform);
    [[nodiscard]] std::optional<bool> prompt_log(std::optional<bool>);
    [[nodiscard]] DialogueStep checkpoint_opening(DialogueTicket);
    [[nodiscard]] DialogueStep preflight(DialogueTicket, bool finalization, bool manual_compact,
                                         std::uint64_t pending_input_tokens);
    [[nodiscard]] DialogueStep preflight(DialogueTicket ticket) {
        return preflight(transfer::move(ticket), false, false, 0);
    }

    [[nodiscard]] DialogueStep preflight(DialogueTicket ticket, bool finalization) {
        return preflight(transfer::move(ticket), finalization, false, 0);
    }

    [[nodiscard]] DialogueStep submit(DialogueTicket);
    [[nodiscard]] DialogueStep accept(DialogueTicket, bool finalization,
                                      std::string fallback_reply);
    [[nodiscard]] DialogueStep accept(DialogueTicket ticket) {
        return accept(transfer::move(ticket), false, {});
    }

    // ``contexts`` is what the tool declared for the user's side of the conversation. It is published once,
    // after the batch's last result: the accepted response is its source, and no tool names a role.
    [[nodiscard]] DialogueStep record_tool_result(DialogueTicket, std::string call_id,
                                                  ir::AuthoredToolResult result,
                                                  std::string timestamp,
                                                  std::function<bool()> commit_delivery,
                                                  std::optional<history::ToolSuccessHint> hint,
                                                  std::vector<history::ToolContextBody> contexts);
    [[nodiscard]] DialogueStep record_tool_result(DialogueTicket ticket, std::string call_id,
                                                  ir::AuthoredToolResult result,
                                                  std::string timestamp) {
        return record_tool_result(transfer::move(ticket), transfer::move(call_id),
                                  transfer::move(result), transfer::move(timestamp), {}, {}, {});
    }

    // Keep the existing ToolBatch ticket reserved while a physical producer
    // commits. No memory lease crosses the asynchronous call.
    [[nodiscard]] std::optional<DialogueFault>
    publish_tool_result(DialogueTicket, std::string, ir::AuthoredToolResult, std::string, bool,
                        std::optional<history::ToolSuccessHint>,
                        std::vector<history::ToolContextBody>);
    [[nodiscard]] DialogueStep finish_tool_result(DialogueTicket, bool);
    [[nodiscard]] channel::ToolEcho tool_echo(DialogueToolRecorded, std::string_view call_id,
                                              std::string_view tag, std::uint64_t round,
                                              std::uint64_t activity_id,
                                              std::string_view alias) const;
    [[nodiscard]] DialogueStep abort_batch(DialogueTicket);
    [[nodiscard]] DialogueStep seal_round(DialogueTicket);
    [[nodiscard]] bool observe_reply_debug(DialogueTicket, model::PromptDebugCode) noexcept;
    [[nodiscard]] DialogueStep close_turn(DialogueTicket, std::optional<DialogueCloseIntent>);
    [[nodiscard]] DialogueStep close_turn(DialogueTicket ticket) {
        return close_turn(transfer::move(ticket), {});
    }

    [[nodiscard]] std::variant<prompt::CompactProjection, DialogueFault> capture_compact();
    [[nodiscard]] DialogueStep compact(DialogueCompactInput);
    [[nodiscard]] DialogueHotCancel cancel_hot_compact(model::budget::PaidHotCompact);
    [[nodiscard]] DialogueStep compact_active(DialogueTicket, DialogueCompactInput);
    [[nodiscard]] DialogueStep refuse_active_compact(DialogueTicket, DialogueFault);
    [[nodiscard]] DialogueStep abandon_active_compact(DialogueTicket);
    [[nodiscard]] std::variant<DialogueResetOffer, DialogueFault> offer_reset(bool clear_personal);
    [[nodiscard]] std::variant<DialogueResetOffer, DialogueFault> offer_reset() {
        return offer_reset(false);
    }

    [[nodiscard]] std::optional<DialogueFault> cancel_reset_offer();
    [[nodiscard]] DialogueStep reset(DialogueResetInput);
    // This separate explicit user entry cannot be reached through model
    // output. The existing native host executes the actual settings CAS.
    [[nodiscard]] DialogueStep control(DialogueControlInput);
    // Fixed cache-owner operation, not a slash or model-generated invocation.
    [[nodiscard]] DialogueStep paid_heartbeat(model::PaidHeartbeat);
    [[nodiscard]] model::ModelAsyncOpened begin_tool_capture(model::HostTextEndpointQuery);
    [[nodiscard]] ToolCaptureTaken take_tool_capture(model::ModelAsyncTicket);
    [[nodiscard]] model::ModelAsyncOpened begin_paid_cancel(model::PaidHeartbeatCancel);
    [[nodiscard]] DialoguePaidCancelTaken take_paid_cancel(model::ModelAsyncTicket);
    [[nodiscard]] DialogueStep advance(DialogueTicket);
    [[nodiscard]] bool side_waiting(DialogueTicket, int fd) const noexcept;
    // Explicit user clarification while preparation or its receipt is
    // outstanding. The old measurement is joined/consumed before a new one.
    [[nodiscard]] std::variant<DialogueClarified, DialogueFault>
    clarify(DialogueTicket, std::vector<DialogueClarification>, std::string timestamp);
    // Latch the current explicit turn only. Stop is observed before
    // submission or at the terminal model boundary, never a hidden retry.
    [[nodiscard]] std::optional<DialogueFault> stop(DialogueTicket);
    // Read-only admission check shared with the enclosing owner graph, so
    // a busy detach never withdraws some domains before discovering another.
    [[nodiscard]] std::optional<DialogueFault> close_refusal() const;
    [[nodiscard]] DialogueClose close();
};
}
