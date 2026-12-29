#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../include/pal_native/resident_slot.hpp"
#include "plugin_control.hpp"
#include "channel_capabilities.hpp"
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
struct HumanLine {
    std::string text;
    // Opaque adapter-assigned authority scope, not model metadata.
    std::uint64_t scope = 0;
    HumanChoice choice{};
    ChannelCapabilities capabilities{};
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
    std::optional<identity::StorageCode> storage{};
    std::optional<identity::StorageExtent> extent{};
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
    std::optional<std::uint64_t> catalogue_generation{};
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
    std::optional<HumanReply> followup{};
    std::optional<Fault> transport{};
    std::optional<std::uint64_t> catalogue_generation{};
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
// The storage lane lends only its physical wake. A join cannot call the
// lane or retain the owner. Zero means readable, otherwise an OS/uv error.
class IdentityReceiptJoiner {
    using Self = IdentityReceiptJoiner;
    struct Operations {
        int (*wait_identity)(Self*, int);
    };
    Operations const* const ops_;
    template <class, class> friend class ::pal::native_v1::ResidentSlot;
    explicit IdentityReceiptJoiner(Operations const* ops) noexcept : ops_(ops) {}
    ~IdentityReceiptJoiner() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.wait_identity = Box::template method<&Impl::wait_identity>()};
    }

  public:
    IdentityReceiptJoiner(IdentityReceiptJoiner const&) = delete;
    IdentityReceiptJoiner& operator=(IdentityReceiptJoiner const&) = delete;
    int wait_identity(int fd) {
        return ops_->wait_identity(this, transfer::move(fd));
    }
};
class DialogueJoiner;
class ConfigurationPort {
    using Self = ConfigurationPort;
    struct Operations {
        ConfigurationReply (*configuration)(Self*, ConfigurationQuery, IdentityReceiptJoiner*);
        ConfigurationReply (*memory_swap_status)(Self*, memory::l3_inventory::SwapStatusQuery,
                                                 IdentityReceiptJoiner*);
        ConfigurationReply (*cache_configuration)(Self*, model::cache_configuration::Patch,
                                                  DialogueJoiner*);
    };
    Operations const* const ops_;
    template <class, class> friend class ::pal::native_v1::ResidentSlot;
    explicit ConfigurationPort(Operations const* ops) noexcept : ops_(ops) {}
    ~ConfigurationPort() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.configuration = Box::template method<&Impl::configuration>(),
                .memory_swap_status = Box::template method<&Impl::memory_swap_status>(),
                .cache_configuration = Box::template method<&Impl::cache_configuration>()};
    }

  public:
    ConfigurationPort(ConfigurationPort const&) = delete;
    [[nodiscard]] auto borrow() {
        return lease::access::make_rw(*this);
    }
    ConfigurationPort& operator=(ConfigurationPort const&) = delete;
    ConfigurationReply configuration(ConfigurationQuery query, IdentityReceiptJoiner* joiner) {
        return ops_->configuration(this, transfer::move(query), transfer::move(joiner));
    }
    ConfigurationReply memory_swap_status(memory::l3_inventory::SwapStatusQuery query,
                                          IdentityReceiptJoiner* joiner) {
        return ops_->memory_swap_status(this, transfer::move(query), transfer::move(joiner));
    }
    ConfigurationReply cache_configuration(model::cache_configuration::Patch patch,
                                           DialogueJoiner* joiner) {
        return ops_->cache_configuration(this, transfer::move(patch), transfer::move(joiner));
    }
};
// A scoped ordinary-text join may open a detached side request without
// entering the normal human command dispatcher recursively. The recipe
// remains bound to the same catalogue receipt and immutable authors.
using HumanSideStart = std::variant<DialogueStep, HumanRefused, HumanFailed>;
[[nodiscard]] HumanReply human_text_result(std::optional<DialogueStep>);
class HumanSideIngress final {
    DialogueTextRecipe recipe_;
    std::uint64_t scope_;

  public:
    [[nodiscard]] std::optional<DialogueStep> finish(DialogueOwner*, DialogueJoiner*, DialogueStep);
    explicit HumanSideIngress(DialogueTextRecipe recipe, std::uint64_t scope)
        : recipe_(transfer::move(recipe)), scope_(scope) {}
    [[nodiscard]] HumanSideStart open(DialogueOwner*, prompt::EpochObservation, std::string,
                                      std::string, bool);
    [[nodiscard]] HumanSideStart begin(DialogueOwner*, HumanLine);
};
// The owner loop holds this writer for one synchronous join. A joiner may
// use the configuration port only inside finish_*; no uv callback retains it.
using ConfigurationAccess = lease::access::exclusive_access<ConfigurationPort>;
// Scope is borrowed only for a synchronous join. A side receipt and
// a text ingress cannot be active in the same join.
struct SideReceipt {};
using JoinSource = std::variant<std::monostate, HumanSideIngress*, SideReceipt>;
struct JoinScope {
    ConfigurationAccess* configuration{};
    JoinSource source{};
};
class DialogueJoiner {
    using Self = DialogueJoiner;
    ResidentSlot<IdentityReceiptJoiner, DialogueJoiner> receipts_{this};
    struct Operations {
        int (*wait_identity)(Self*, int);
        std::optional<DialogueStep> (*join)(Self*, DialogueOwner*, DialogueStep, JoinScope);
    };
    Operations const* const ops_;
    template <class, class> friend class ::pal::native_v1::ResidentSlot;
    explicit DialogueJoiner(Operations const* ops) noexcept : ops_(ops) {}
    ~DialogueJoiner() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.wait_identity = Box::template method<&Impl::wait_identity>(),
                .join = Box::template method<&Impl::join>()};
    }

  public:
    DialogueJoiner(DialogueJoiner const&) = delete;
    DialogueJoiner& operator=(DialogueJoiner const&) = delete;
    int wait_identity(int fd) {
        return ops_->wait_identity(this, transfer::move(fd));
    }
    std::optional<DialogueStep> join(DialogueOwner* owner, DialogueStep step, JoinScope scope) {
        return ops_->join(this, transfer::move(owner), transfer::move(step), transfer::move(scope));
    }

    [[nodiscard]] IdentityReceiptJoiner* receipts() noexcept {
        return &receipts_;
    }
    [[nodiscard]] std::optional<DialogueStep> finish(DialogueOwner* owner, DialogueStep step) {
        return join(owner, transfer::move(step), {});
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
    [[nodiscard]] bool configure_refresh(port::Owner<HumanModelRefreshSource>);
    [[nodiscard]] bool activate(std::uint64_t catalogue_generation);
    [[nodiscard]] PluginCommandReceipt publish_plugin_commands(PluginCommands,
                                                               PluginPublishBarrier);
    [[nodiscard]] PluginCommandReceipt publish_plugin_commands(PluginCommands commands) {
        return publish_plugin_commands(transfer::move(commands), {});
    }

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
