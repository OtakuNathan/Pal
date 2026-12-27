#pragma once
#include "../include/pal_native/transfer.hpp"
#include "plugin_control.hpp"
#include "configuration_directory_values.hpp"
#include "../history/l3_inventory_values.hpp"
#include "dialogue.hpp"
#include "dialogue_effects.hpp"
#include "configuration_query.hpp"
#include "../channel/command_menu.hpp"
#include "plugin_inventory.hpp"
#include "../identity/read_values.hpp"
#include "../control/route_status.hpp"

namespace pal::native_v1::control {
enum class PendingCode : unsigned;
}
namespace pal::native_v1::bootstrap {
// The trusted human ingress adapter supplies this value. No model output,
// tool result or general event can enter this command namespace.
struct HumanModelChoice {
    std::string identity, token;
};
struct HumanResetChoice {
    std::string identity, token;
};
enum class HumanMenuKind { model, panel };
struct HumanMenuChoice {
    std::string identity, token;
    HumanMenuKind kind = HumanMenuKind::model;
};
using HumanChoice =
    std::variant<std::monostate, HumanModelChoice, HumanResetChoice, HumanMenuChoice>;
struct HumanControlCapabilities {
    bool model_confirmation = false, reset_confirmation = false, model_menu = false,
         control_panel = false;
};
struct HumanLine {
    std::string text;
    // Opaque adapter-assigned authority scope, not model metadata.
    std::uint64_t scope = 0;
    HumanChoice choice{};
    HumanControlCapabilities capabilities{};
};
struct HumanMenuButton {
    std::string label, token;
};
struct HumanMenuCard {
    std::string identity;
    std::vector<HumanMenuButton> buttons;
    HumanMenuKind kind = HumanMenuKind::model;
};
struct HumanEmpty {};
struct HumanQuit {};
struct HumanInterruptIdle {};
struct HumanLogRequest {
    std::optional<bool> setting;
};
struct HumanLogState {
    bool enabled;
};
// Only a normalized, trusted human input may enter this control path.
enum class HumanImmediateControl { interrupt, status, side_question, panel, compact };
// Owning result of the committed human command registry's classification.
// Only a human ingress may request this; model output has no such port.
enum class HumanControlRoute {
    ordinary,
    catalogue,
    interrupt,
    status,
    quit,
    side_question,
    invalid_side_question,
    review_open,
    invalid_review,
    plugin,
    unavailable
};
struct HumanControlPlan {
    HumanControlRoute route;
    std::string text;
    std::optional<PluginCommandCall> plugin{};
    bool public_panel = false;
    bool compact = false;
};
[[nodiscard]] std::optional<HumanImmediateControl> immediate_control(HumanControlRoute) noexcept;
[[nodiscard]] std::optional<HumanImmediateControl> human_immediate_candidate(std::string text);
[[nodiscard]] std::optional<std::string> human_side_question(std::string text);
enum class HumanRefusal {
    unknown_command,
    no_confirmation,
    identity_profile,
    effort,
    unknown_endpoint,
    switch_advice,
    no_active_model,
    log_usage,
    cache_policy_usage
};
enum class HumanError {
    not_ready,
    invalid_input,
    timestamp,
    handoff_prepare,
    selection_wait,
    selection_commit,
    compact_prepare,
    compact_wait,
    compact_result,
    effort_read,
    catalogue_view,
    epoch,
    fixed_prompt,
    turn_prepare,
    turn_wait,
    turn,
    reset_prepare,
    reset_wait,
    refresh_wait,
    status,
    pending_control,
    cache_policy
};
struct HumanControlEvidence {
    std::optional<DialogueControlReceipt> receipt;
    std::optional<DialogueFault> fault;
};
struct HumanIdentityEvidence {
    std::optional<persistence::Failure> transport;
    std::optional<identity::StorageCode> storage;
    std::optional<identity::StorageExtent> extent;
    int sqlite = 0, cleanup = 0;
    bool invalid_profile = false;
};
struct HumanRefused {
    HumanRefusal reason;
    HumanControlEvidence evidence{};
    std::optional<HumanIdentityEvidence> identity{};
};
struct HumanFailed {
    HumanError stage;
    HumanControlEvidence control{};
    std::optional<DialogueFault> fault{};
    std::optional<control::PendingCode> pending{};
};
using HumanPanelSelection = std::variant<HumanControlPlan, HumanRefused, HumanFailed>;
struct HumanCompactRefused {
    DialogueFault fault;
};
struct HumanResetOffered {
    std::string request_id;
    std::uint64_t sequence;
    std::string confirm_token, cancel_token;
    bool clear_personal = false;
};
struct HumanResetCancelled {};
struct HumanResetRefused {
    DialogueFault fault;
};
struct HumanAdvice {
    DialogueControlReceipt receipt;
    bool direct, compact;
    std::optional<HumanModelChoice> card{};
    std::string back_token{};
};
struct HumanRefreshSourceRefused {
    HumanRefreshSourceError reason;
};
using HumanReply =
    std::variant<HumanEmpty, HumanQuit, HumanInterruptIdle, HumanLogRequest, HumanLogState,
                 HumanCommandCatalog, DialogueStatus, HumanRefused, HumanFailed,
                 HumanCompactRefused, HumanAdvice, model::HostCatalogueEffortReadReceipt,
                 model::HostCatalogueEffortReceipt, model::HostCatalogueViewReceipt,
                 model::HostSelectionReceipt, DialogueCompactReport, DialogueHandoffReport,
                 DialogueTurn, HumanResetOffered, HumanResetCancelled, HumanResetRefused,
                 DialogueResetReport, HumanRefreshSourceRefused, model::HostCatalogueRefreshReceipt,
                 model::HostCacheConfigurationObservation>;

// A one-receipt human catalogue operation separates request preparation
// from receipt interpretation. The owner-loop adapter may suspend on the
// existing DialogueWait without retaining a command stack or user buffer.
enum class HumanCatalogueCommand {
    list_models,
    target_effort,
    current_effort,
    commit_effort,
    cache_policy
};
struct HumanCatalogueExpectation {
    HumanCatalogueCommand command;
    std::string endpoint;
    std::optional<model::cache_configuration::Mode> cache_mode{};
    bool model_menu = false;
};
struct HumanCatalogueOperation {
    CatalogueControlInput input;
    HumanCatalogueExpectation expected;
};
[[nodiscard]] HumanCatalogueOperation human_catalogue_view(std::uint64_t generation);
[[nodiscard]] HumanCatalogueOperation
human_target_effort(std::uint64_t generation, std::string endpoint, std::string timestamp);
[[nodiscard]] HumanCatalogueOperation human_current_effort(std::uint64_t generation,
                                                           std::string timestamp);
[[nodiscard]] HumanCatalogueOperation human_commit_effort(std::uint64_t generation,
                                                          std::string level, std::string timestamp);
[[nodiscard]] HumanReply human_catalogue_reply(HumanCatalogueExpectation,
                                               std::optional<DialogueStep>);

// Value continuations of one generated HumanSessionPhase Consume/Finish
// transaction. The only receipt source is the same DialogueOwner lane.
struct HumanSwitchRoute {
    std::string endpoint, level;
    bool model_menu = false;
};
struct HumanSwitchAdvice {
    bool model_menu = false;
};
struct HumanSwitchConfirm {};
struct HumanProfileRead {
    std::variant<DialogueConfirmSelection, DialogueCompactInput, DialogueResetInput> operation;
    std::optional<IdentityPromptWait> waiting;
    bool hot_cancelled = false;
    [[nodiscard]] bool cancel_hot(model::budget::PaidHotCompact permit) {
        auto* compact = std::get_if<DialogueCompactInput>(&operation);
        if (!compact || compact->hot_compact != permit)
            return false;
        hot_cancelled = true;
        return true;
    }
};
struct HumanCompactCompletion {};
struct HumanResetOfferCompletion {};
struct HumanResetCompletion {
    identity::PromptText profile;
};
struct HumanResetCleanup {
    HumanReply reply;
};
struct HumanRefreshReadCompletion {};
struct HumanRefreshCommitCompletion {};
struct HumanRecipeRebind {
    HumanReply outcome;
    std::optional<std::string> expected_endpoint;
    bool allow_absent = false;
    bool require_absent = false;
    std::optional<std::uint64_t> catalogue_generation;
};
using HumanResidentContinuation =
    std::variant<HumanCatalogueExpectation, HumanSwitchRoute, HumanSwitchAdvice, HumanProfileRead,
                 HumanSwitchConfirm, HumanCompactCompletion, HumanResetOfferCompletion,
                 HumanResetCompletion, HumanResetCleanup, HumanRefreshReadCompletion,
                 HumanRefreshCommitCompletion, HumanRecipeRebind>;
struct HumanResidentQuery {
    ResidentControlWork input;
    HumanResidentContinuation next;
};
struct HumanResidentReply {
    HumanReply reply;
    DialogueRecipeChange recipe{KeepDialogueRecipe{}};
    std::optional<HumanReply> followup;
    std::optional<Fault> transport;
    std::optional<std::uint64_t> catalogue_generation;
    std::optional<HumanMenuCard> menu{};
};
using HumanResidentStep = std::variant<HumanResidentQuery, HumanResidentReply>;

struct HumanSessionOptions {
    std::uint64_t fallback_output, context_margin;
    std::uint32_t request_ms, compact_ms;
    bool stream = false, review = false;
    CacheControlMount cache_control = CacheControlMount::configured;
    prompt::ToolGuidanceSource tool_guidance{};
};
// The join adapter owns the event loop and exact physical receipt watches.
// The synchronous owner borrow is scoped to this call and cannot escape
// into the input buffer or be retained by a dialogue controller.
// Closed set of human configuration operations in this composition.
// Each command reaches its owning domain, not a model or tool route.
struct ConfigurationUnavailable {};
struct MemoryInspectionReceipt {
    ConfigurationQuery query;
    memory::l3_inventory::Inspection outcome;
};
using ConfigurationReply =
    std::variant<ConfigurationUnavailable, identity::ServiceReply, identity::ReadFailure,
                 control::RegistryStatus, model::cache_configuration::Receipt,
                 model::HostCacheConfigurationObservation, MemoryInspectionReceipt,
                 ProviderLifecycleReceipt, PluginInventoryReceipt, PluginInventoryFailure,
                 configuration::Fault>;
struct ConfigurationReadWait {
    ConfigurationQuery query;
    std::uint64_t sequence;
    int fd;
    bool operator==(ConfigurationReadWait other) const noexcept {
        return query == other.query && sequence == other.sequence && fd == other.fd;
    }
};
struct ConfigurationReadWake {
    ConfigurationReadWait wait;
    int system = 0;
};
using ConfigurationStep =
    std::variant<ConfigurationReply, ConfigurationReadWait, model::cache_configuration::Command>;
class IdentityReceiptJoiner {
  public:
    virtual ~IdentityReceiptJoiner() = default;
    // Shared by identity and Memory storage lanes. Only observes the exact physical wake; it cannot call the lane or
    // retain owner state. Zero means readable, otherwise a typed OS/uv error.
    [[nodiscard]] virtual int wait_identity(int fd) = 0;
};
class DialogueJoiner;
class ConfigurationPort {
  public:
    virtual ~ConfigurationPort() = default;
    [[nodiscard]] virtual ConfigurationReply configuration(ConfigurationQuery,
                                                           IdentityReceiptJoiner*) = 0;
    [[nodiscard]] virtual ConfigurationReply
    memory_swap_status(memory::l3_inventory::SwapStatusQuery, IdentityReceiptJoiner*) {
        return ConfigurationUnavailable{};
    }
    [[nodiscard]] virtual ConfigurationReply cache_configuration(model::cache_configuration::Patch,
                                                                 DialogueJoiner*) {
        return ConfigurationUnavailable{};
    }
};
// A scoped ordinary-text join may open a detached side request without
// entering the normal human command dispatcher recursively. The recipe
// remains bound to the same catalogue receipt and immutable authors.
using HumanSideStart = std::variant<DialogueStep, HumanRefused, HumanFailed>;
[[nodiscard]] HumanReply human_text_result(std::optional<DialogueStep>);
class HumanSideIngress {
  public:
    virtual ~HumanSideIngress() = default;
    [[nodiscard]] virtual HumanSideStart begin(DialogueOwner*, HumanLine) = 0;
};
// The owner loop holds this writer for one synchronous join. A joiner may
// use the configuration port only inside finish_*; no uv callback retains it.
using ConfigurationAccess = lease::access::exclusive_access<ConfigurationPort>;
class DialogueJoiner : public IdentityReceiptJoiner {
  public:
    virtual ~DialogueJoiner() = default;
    [[nodiscard]] virtual std::optional<DialogueStep> finish(DialogueOwner*, DialogueStep) = 0;
    // Both borrows remain on the owner thread for this synchronous receipt
    // join. No adapter may retain them, including in its uv callbacks.
    [[nodiscard]] virtual std::optional<DialogueStep>
    finish_with_configuration(DialogueOwner* owner, DialogueStep step, ConfigurationAccess*) {
        return finish(owner, transfer::move(step));
    }
    [[nodiscard]] virtual std::optional<DialogueStep>
    finish_side_with_configuration(DialogueOwner* owner, DialogueStep step,
                                   ConfigurationAccess* configuration) {
        return finish_with_configuration(owner, transfer::move(step), configuration);
    }
    [[nodiscard]] virtual std::optional<DialogueStep>
    finish_text(DialogueOwner* owner, DialogueStep step, HumanSideIngress*) {
        return finish(owner, transfer::move(step));
    }
    [[nodiscard]] virtual std::optional<DialogueStep>
    finish_text_with_configuration(DialogueOwner* owner, DialogueStep step, HumanSideIngress*,
                                   ConfigurationAccess* configuration) {
        return finish_with_configuration(owner, transfer::move(step), configuration);
    }
};
using HumanTextRecipe = std::variant<DialogueTextRecipe, HumanRefused, HumanFailed>;
class HumanDialogueSession final {
    class Impl;
    std::unique_ptr<Impl> impl_;

  public:
    explicit HumanDialogueSession(HumanSessionOptions);
    ~HumanDialogueSession();
    HumanDialogueSession(HumanDialogueSession const&) = delete;
    HumanDialogueSession& operator=(HumanDialogueSession const&) = delete;
    [[nodiscard]] bool configure_identity(std::string database, std::optional<std::string> fixture);
    [[nodiscard]] bool initialize_identity(bool cold, IdentityReceiptJoiner*);
    [[nodiscard]] bool configure_refresh(std::unique_ptr<HumanModelRefreshSource>);
    [[nodiscard]] bool activate(std::uint64_t catalogue_generation);
    [[nodiscard]] PluginCommandReceipt publish_plugin_commands(PluginCommands,
                                                               PluginPublishBarrier = {});
    [[nodiscard]] bool admits_plugin_command(PluginCommandCall) const;
    [[nodiscard]] PluginActionResolution resolve_plugin_action(PluginActionQuery) const;
    [[nodiscard]] bool close();
    [[nodiscard]] ConfigurationReply configuration(ConfigurationQuery, IdentityReceiptJoiner*);
    [[nodiscard]] ConfigurationStep begin_configuration(ConfigurationQuery);
    [[nodiscard]] ConfigurationStep resume_configuration(ConfigurationReadWake);
    [[nodiscard]] HumanReply consume(DialogueOwner*, DialogueJoiner*, HumanLine);
    // The actual host composition supplies its full ConfigurationPort for
    // every scoped join, including in-flight ordinary human generation.
    [[nodiscard]] HumanReply consume(DialogueOwner*, DialogueJoiner*, HumanLine,
                                     ConfigurationPort*);
    [[nodiscard]] HumanTextRecipe prepare_text_recipe(DialogueOwner*, DialogueJoiner*);
    [[nodiscard]] AutoProfileResult auto_profile(AutoProfileInput);
    [[nodiscard]] HumanReply active_panel();
    [[nodiscard]] HumanControlPlan classify_control(std::string) const;
    [[nodiscard]] std::optional<channel::CommandMenu> command_menu();
    [[nodiscard]] HumanPanelSelection select_panel(HumanMenuChoice, std::uint64_t scope);
    [[nodiscard]] HumanResidentStep begin_resident_control(HumanLine);
    [[nodiscard]] HumanResidentStep begin_resident_hot_compact(model::budget::PaidHotCompact);
    [[nodiscard]] HumanResidentStep resume_resident_control(HumanResidentContinuation,
                                                            CatalogueControlResult,
                                                            DialogueEpochResult);
    [[nodiscard]] bool abandon_resident_control();
    [[nodiscard]] bool retire_resident_advice(std::uint64_t scope);
    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] bool consuming() const noexcept;
};
[[nodiscard]] bool compact_complete(DialogueCompactReport const*) noexcept;
}
