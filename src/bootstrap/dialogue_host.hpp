#pragma once
#include "review_provider.hpp"
#include "dialogue_session.hpp"
#include "installed_owner_roster.hpp"
#include "../channel/local_endpoint.hpp"
#include "bundle_deployment.hpp"
#include "runtime_root_lease.hpp"
#include "pal_native/runtime_config.hpp"

namespace pal::native_v1::bootstrap {
// Composition of the existing ordinary-human-only native owners. The
// resident-affine embedding supplies a local deployment and receipt joiner, not business
// effects or a command execution callback.
enum class HumanStartupStage {
    root,
    root_lock,
    database,
    deployment,
    configuration,
    identity,
    identity_profile,
    key,
    restore_wait,
    restore,
    epoch,
    secret_store,
    settings,
    catalogue,
    timestamp,
    selection,
    control_routes,
    endpoint_migration,
    memory_inspection,
    configuration_directory,
    configured_channel,
    allocation
};
using HumanStartupEvidence =
    std::variant<std::monostate, config::DialogueConfigFailure, persistence::Failure, DialogueFault,
                 DialogueControlReceipt, model::CloseResult, model::HostPersistedCatalogueReceipt,
                 RuntimeLeaseFailure, EndpointMigrationFenceFailure, BundleFailure,
                 configuration::Fault, channel::LocalSelectionFailure>;
struct HumanHostClose {
    bool controls_closed = true;
    DialogueClose dialogue{true, {}};
    RuntimeLeaseCleanup lease{};
    persistence::Failure memory_inspection{};
    std::optional<configuration::Fault> configuration_directory{};
};
struct HumanStartupFailure {
    HumanStartupStage stage;
    HumanStartupEvidence evidence{};
    HumanHostClose cleanup{};
};
// The admitted adapter allocates nonzero scope/request identifiers, and
// keeps protocol-specific reply targets exclusively in its own owner.
// A scope must not be reused for a different connection/actor lifetime.
struct HumanReplyRoute {
    std::uint64_t scope, request;
    bool operator==(HumanReplyRoute other) const noexcept {
        return scope == other.scope && request == other.request;
    }
};
struct HumanEnvelope {
    HumanReplyRoute route;
    std::variant<std::string, history::HumanBody> input;
};
struct HumanDelivery {
    HumanReplyRoute route;
    HumanReply reply;
};
class HumanDialogueHost;
struct HumanHostReady {
    std::unique_ptr<HumanDialogueHost> host;
    DialogueStarted restored;
    model::HostCatalogueSettingsReceipt selection;
    std::string root; // canonical directory bound by the retained runtime lease
    std::optional<channel::ConfiguredChannelPlan> configured_channel;
};
using HumanHostStartup = std::variant<HumanHostReady, HumanStartupFailure>;
// A unique native domain transfer for the common owner loop. The host
// keeps its runtime lock and other owner lifetimes until exact return.
struct HumanHostTextGraph {
    std::uint64_t ticket, generation;
    std::unique_ptr<DialogueOwner> owner;
    std::optional<DialogueTextRecipe> recipe;
};
using HumanHostTextTransfer = std::variant<HumanHostTextGraph, HumanRefused, HumanFailed>;
class HumanDialogueHost final {
    ResidentSlot<ConfigurationPort, HumanDialogueHost> configuration_slot_{this};
    class Impl;
    std::unique_ptr<Impl> impl_;
    class Construction {
        friend class HumanDialogueHost;
        explicit Construction() = default;
    };

  public:
    explicit HumanDialogueHost(Construction);
    [[nodiscard]] ConfigurationAccess borrow_configuration() {
        return configuration_slot_.borrow();
    }
    ~HumanDialogueHost();
    HumanDialogueHost(HumanDialogueHost const&) = delete;
    HumanDialogueHost& operator=(HumanDialogueHost const&) = delete;
    struct Channels {
        channel::LocalMountMode mode;
        std::vector<channel::ExternalChannelKind> external;
        channel::ExternalProviderSource source;
    };
    struct Session {
        bool stream;
        bool review;
        prompt::ToolGuidanceSource tool_guidance;
    };
    // Only a complete startup may publish an owning host. A refusal retains
    // the failed operation evidence and the physical cleanup result.
    [[nodiscard]] static HumanHostStartup
    open(std::string root, std::optional<std::string> manifest, DialogueJoiner*);
    [[nodiscard]] static HumanHostStartup
    open(std::string root, std::optional<std::string> manifest, DialogueJoiner*, bool stream);
    [[nodiscard]] static HumanHostStartup
    open(std::string root, std::optional<std::string> manifest, DialogueJoiner*, Channels, Session,
         std::optional<RuntimeRootLease> admitted, std::optional<InstalledOwnerRoster> installed);
    [[nodiscard]] HumanDelivery consume(DialogueJoiner*, HumanEnvelope);
    // Resume only an exact, previously admitted side receipt after the
    // ordinary reply has been independently published.
    [[nodiscard]] HumanReply finish_side(DialogueJoiner*, DialogueWait);
    [[nodiscard]] HumanHostTextTransfer transfer_text_graph(DialogueJoiner*);
    [[nodiscard]] std::optional<channel::CommandMenu> cold_command_menu();
    [[nodiscard]] bool join_text_graph(std::uint64_t ticket, DialogueClose);
    // The retained human controller is reachable only through the exact
    // owner-loop graph loan; no second command registry is constructed.
    [[nodiscard]] AutoProfileResult text_auto_profile(std::uint64_t ticket, AutoProfileInput);
    [[nodiscard]] PluginCommandReceipt publish_text_commands(std::uint64_t ticket, PluginCommands,
                                                             PluginPublishBarrier);
    [[nodiscard]] PluginActionResolution resolve_text_action(std::uint64_t ticket,
                                                             PluginActionQuery) const;
    [[nodiscard]] std::optional<channel::CommandMenu> text_command_menu(std::uint64_t ticket);
    [[nodiscard]] HumanReply active_text_panel(std::uint64_t ticket);
    [[nodiscard]] HumanControlPlan classify_text_control(std::uint64_t ticket, std::string) const;
    [[nodiscard]] HumanPanelSelection select_text_panel(std::uint64_t ticket, HumanMenuChoice,
                                                        std::uint64_t scope);
    [[nodiscard]] HumanResidentStep begin_text_control(std::uint64_t ticket, HumanLine);
    [[nodiscard]] HumanResidentStep begin_text_hot_compact(std::uint64_t ticket,
                                                           model::budget::PaidHotCompact);
    [[nodiscard]] HumanResidentStep resume_text_control(std::uint64_t ticket,
                                                        HumanResidentContinuation,
                                                        CatalogueControlResult,
                                                        DialogueEpochResult);
    [[nodiscard]] bool abandon_text_control(std::uint64_t ticket);
    [[nodiscard]] bool retire_text_advice(std::uint64_t ticket, std::uint64_t scope);
    [[nodiscard]] ConfigurationStep
    begin_text_configuration(std::uint64_t ticket, ConfigurationQuery,
                             std::optional<model::cache_configuration::Patch>, bool cache_idle,
                             std::optional<memory::index_refresh::Request>,
                             port::Owner<memory::index_refresh::Operation>,
                             std::optional<memory::l3_inventory::SwapStatusQuery>);
    [[nodiscard]] std::optional<ConfigurationReply> begin_text_memory_effect(std::uint64_t ticket,
                                                                             ConfigurationQuery,
                                                                             bool cache_idle,
                                                                             bool joined_pause);
    [[nodiscard]] std::optional<ConfigurationReply>
    begin_text_memory_effect(std::uint64_t ticket, ConfigurationQuery query, bool cache_idle) {
        return begin_text_memory_effect(ticket, transfer::move(query), cache_idle, false);
    }

    [[nodiscard]] ConfigurationReply finish_text_memory_effect(std::uint64_t ticket,
                                                               ConfigurationReply);
    [[nodiscard]] std::optional<config::plugins::Roster>
    plugin_declarations(std::uint64_t ticket) const;
    [[nodiscard]] std::optional<ConfigurationReply>
    begin_text_plugin_inspection(std::uint64_t ticket);
    [[nodiscard]] ConfigurationReply finish_text_plugin_inspection(std::uint64_t ticket,
                                                                   InstalledRegistryObservation);

    [[nodiscard]] ConfigurationStep resume_text_configuration(std::uint64_t ticket,
                                                              ConfigurationReadWake);
    [[nodiscard]] ConfigurationReply finish_text_cache(std::uint64_t ticket,
                                                       CatalogueControlResult);
    [[nodiscard]] HumanHostClose close();
    [[nodiscard]] std::optional<ReviewProviderSelection> review_provider_selection() const noexcept;
    [[nodiscard]] bool physical_admission_current() const noexcept;
    [[nodiscard]] ConfigurationReply configuration(ConfigurationQuery, IdentityReceiptJoiner*);
    [[nodiscard]] ConfigurationReply memory_swap_status(memory::l3_inventory::SwapStatusQuery,
                                                        IdentityReceiptJoiner*);

  private:
    [[nodiscard]] ConfigurationReply
    read_configuration(ConfigurationQuery, IdentityReceiptJoiner*,
                       std::optional<memory::l3_inventory::SwapStatusQuery>);

  public:
    [[nodiscard]] ConfigurationReply cache_configuration(model::cache_configuration::Patch,
                                                         DialogueJoiner*);
};
}
