#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dialogue_host.hpp"
#include "plugin_storage.hpp"
#include "../channel/configured_local_endpoint.hpp"
#include "configuration_directory.hpp"
#include "../history/l3_inventory_lane.hpp"
#include "../persistence/runtime_key.hpp"
#include <cstdio>
#include <openssl/rand.h>
#include <filesystem>
#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <cerrno>
#include <array>
#include "configuration_joiner.hpp"
#include "pal_native/thread_affinity.hpp"
#include "pal_native/storage/owner.hpp"
#include <unistd.h>

namespace pal::native_v1::bootstrap {
namespace {
namespace m = model;
namespace p = persistence;
using Json = ir::Json;
constexpr std::size_t max_line = 1024 * 1024;
struct Descriptor {
    int fd = -1;
    ~Descriptor() {
        if (fd >= 0)
            ::close(fd);
    }
};
std::optional<std::string> read_manifest(std::string path) {
    // A cold control reads only a bounded regular manifest. A replaced
    // FIFO/device must not block the resident waiting for input.
    Descriptor file{
        ::pal::native_v1::posix::open_file(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
    struct stat info{};
    if (file.fd < 0 || ::fstat(file.fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) > max_line)
        return {};
    std::string data;
    data.reserve(static_cast<std::size_t>(info.st_size));
    char bytes[4096];
    for (;;) {
        auto count = ::read(file.fd, bytes, sizeof(bytes));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 || static_cast<std::size_t>(count) > max_line - data.size())
            return {};
        if (!count)
            break;
        data.append(bytes, static_cast<std::size_t>(count));
    }
    auto fd = std::exchange(file.fd, -1);
    if (::close(fd))
        return {};
    return data;
}
std::optional<std::string> field(Json const* value, std::string_view key) {
    auto it = value->find(std::string(key));
    if (it == value->end() || !it->is_string())
        return {};
    auto text = it->get<std::string>();
    if (text.find('\0') != text.npos)
        return {};
    return text;
}
bool exact(Json const* value, std::initializer_list<std::string_view> keys) {
    if (!value->is_object() || value->size() != keys.size())
        return false;
    for (auto key : keys)
        if (!value->contains(std::string(key)))
            return false;
    return true;
}
struct Deployment {
    std::optional<std::string> system;
    m::HostEndpointPolicyQuery query;
    std::vector<p::manifest::Module> modules;
};
std::optional<std::vector<p::manifest::Module>> passive_roster(Json const* value) {
    // The trusted deployment names mounted modules. Their schemas and
    // restoration order come from the built-in native owners, not the disk.
    if (!value->is_array() || value->empty() || value->size() > 3)
        return {};
    std::vector<p::manifest::Module> result;
    bool memory = false, checklist = false, execution = false;
    for (auto item = (*value).cbegin(); item != (*value).cend(); ++item) {
        if (!item->is_string())
            return {};
        if (*item == "memory" && !memory) {
            result.push_back(memory_declaration());
            memory = true;
        } else if (*item == "checklist" && !checklist) {
            result.push_back(checklist_declaration());
            checklist = true;
        } else if (*item == "execution" && !execution) {
            result.push_back(execution_declaration());
            execution = true;
        } else
            return {};
    }
    if (!memory)
        return {};
    return result;
}
std::optional<Deployment> deployment(std::string path) {
    auto bytes = read_manifest(transfer::move(path));
    if (!bytes)
        return {};
    auto parsed = ir::parse_json(*bytes);
    auto* value = std::get_if<Json>(&parsed);
    if (!value)
        return {};
    auto schema = field(value, "schema");
    std::optional<std::string> system;
    std::optional<std::vector<p::manifest::Module>> modules;
    if (schema == "pal.native.dialogue.v1") {
        if (!exact(value, {"schema", "system", "shapes", "assemblies", "strategies", "selections"}))
            return {};
        auto declared = field(value, "system");
        if (!declared || prompt::trim_render_text(*declared).empty())
            return {};
        system.emplace(*transfer::move(declared));
    } else if (schema == "pal.native.dialogue.v2") {
        if (!exact(value, {"schema", "shapes", "assemblies", "strategies", "selections"}))
            return {};
    } else if (schema == "pal.native.dialogue.v3" || schema == "pal.native.dialogue.v4") {
        if (schema == "pal.native.dialogue.v3") {
            if (!exact(value,
                       {"schema", "modules", "shapes", "assemblies", "strategies", "selections"}))
                return {};
        } else if (!exact(value,
                          {"schema", "modules", "shapes", "assemblies", "strategies", "transport"}))
            return {};
        auto roster = passive_roster(&((*value)["modules"]));
        if (!roster)
            return {};
        modules.emplace(*transfer::move(roster));
    } else
        return {};
    if (!modules)
        modules.emplace().push_back(memory_declaration());
    Deployment result{transfer::move(system), {}, *transfer::move(modules)};
    auto artifacts = [value](char const* key, std::vector<m::ColdImageArtifact>* out) {
        auto const* array = &(*value)[key];
        if (!array->is_array() || array->empty())
            return false;
        for (auto item = (*array).cbegin(); item != (*array).cend(); ++item) {
            if (!exact(&*item, {"identity", "path", "revision"}))
                return false;
            auto identity = field(&*item, "identity"), file = field(&*item, "path"),
                 revision = field(&*item, "revision");
            if (!identity || identity->empty() || !file ||
                !std::filesystem::path(*file).is_absolute() || !revision || revision->empty())
                return false;
            out->push_back(
                {*transfer::move(identity), *transfer::move(file), *transfer::move(revision)});
        }
        return true;
    };
    if (!artifacts("shapes", &result.query.shapes) ||
        !artifacts("assemblies", &result.query.assemblies) ||
        !artifacts("strategies", &result.query.strategies))
        return {};
    if (schema == "pal.native.dialogue.v4") {
        auto const* transport = &(*value)["transport"];
        if (!exact(transport, {"ca", "direct"}) || !(*transport)["direct"].is_boolean())
            return {};
        auto ca = field(transport, "ca");
        if (!ca)
            return {};
        result.query.declared_transport.emplace(
            m::ColdDeclaredTransport{*transfer::move(ca), (*transport)["direct"].get<bool>()});
        return result;
    }
    auto const* selections = &(*value)["selections"];
    if (!selections->is_array() || selections->empty())
        return {};
    for (auto item = (*selections).cbegin(); item != (*selections).cend(); ++item) {
        if (!exact(&*item, {"endpoint", "assembly", "strategy", "ca", "direct"}) ||
            !(*item)["direct"].is_boolean())
            return {};
        auto endpoint = field(&*item, "endpoint"), assembly = field(&*item, "assembly"),
             strategy = field(&*item, "strategy"), ca = field(&*item, "ca");
        if (!endpoint || endpoint->empty() || !assembly || assembly->empty() || !strategy ||
            strategy->empty() || !ca)
            return {};
        result.query.selections.push_back({*transfer::move(endpoint), *transfer::move(assembly),
                                           *transfer::move(strategy), *transfer::move(ca),
                                           (*item)["direct"].get<bool>()});
    }
    return result;
}
// The source retains the actual startup composition and only proposes a
// fresh trusted model inventory. It cannot remount other resident owners.
class ManifestModelRefreshSource final {
    std::string path_;
    std::optional<std::string> system_;
    std::vector<p::manifest::Module> modules_;
    std::uint64_t attempts_;
    static std::vector<p::manifest::Module> ordered(std::vector<p::manifest::Module> modules) {
        std::ranges::sort(modules, {}, &p::manifest::Module::id);
        return modules;
    }

  public:
    ManifestModelRefreshSource(std::string path, std::optional<std::string> system,
                               std::vector<p::manifest::Module> modules, std::uint64_t attempts)
        : path_(transfer::move(path)), system_(transfer::move(system)),
          modules_(ordered(transfer::move(modules))), attempts_(attempts) {}
    HumanRefreshSourceRead read() const {
        auto candidate = deployment(path_);
        if (!candidate)
            return HumanRefreshSourceError::invalid_deployment;
        if (candidate->system != system_ ||
            ordered(std::exchange(candidate->modules, {})) != modules_)
            return HumanRefreshSourceError::changed_composition;
        candidate->query.default_recovery_attempts = attempts_;
        return std::exchange(candidate->query, {});
    }
};
// The installed bundle has one immutable image inventory. New endpoint
// declarations may be refreshed, but changed on-disk images cannot claim
// to be the already-loaded generation. Explicit deployment mode retains
// its separately admitted image refresh path.
class BundleModelRefreshSource final {
    m::HostEndpointPolicyQuery initial_;
    std::uint64_t attempts_;

  public:
    BundleModelRefreshSource(m::HostEndpointPolicyQuery initial, std::uint64_t attempts)
        : initial_(transfer::move(initial)), attempts_(attempts) {}
    HumanRefreshSourceRead read() const {
        auto bundle = read_native_bundle();
        if (!std::holds_alternative<BundleInventory>(bundle))
            return HumanRefreshSourceError::invalid_deployment;
        auto inventory = std::get<BundleInventory>(transfer::move(bundle));
        if (!same_bundle_images(initial_, inventory.query))
            return HumanRefreshSourceError::changed_composition;
        inventory.query.default_recovery_attempts = attempts_;
        return transfer::move(inventory).query;
    }
};
}

class HumanDialogueHost::Impl {
  public:
    const ThreadAffinity thread{};
    bool on_owner() const noexcept {
        return thread.here();
    }
    std::optional<RuntimeRootLease> guard;
    std::string root;
    config::RuntimeConfig storage_configuration;
    std::optional<memory::l3_inventory::Lane> memory_inspection;
    std::optional<HumanDialogueSession> human;
    std::unique_ptr<DialogueOwner> owner;
    std::optional<std::uint64_t> text_loan;
    std::optional<DialogueClose> text_close;
    std::unique_ptr<configuration::Directory> configuration_routes;
    std::optional<PluginInventoryReceipt> plugin_inventory;
    std::optional<configuration::Lease> configuration_lease;
    std::optional<ConfigurationReadWait> configuration_wait;
    // Startup retains the only host until every admission and recovery
    // receipt is known. Only a successful open can transfer its ownership.
    struct Startup;
    ConfigurationReply settle_configuration(ConfigurationReply value) {
        if (!configuration_lease)
            return ConfigurationUnavailable{};
        if (auto fault = configuration_routes->settle(lease::access::make_rw(*configuration_lease)))
            return *fault;
        configuration_lease.reset();
        configuration_wait.reset();
        return value;
    }
    ConfigurationStep publish_configuration_step(ConfigurationStep step) {
        if (std::holds_alternative<ConfigurationReply>(step))
            return settle_configuration(std::get<ConfigurationReply>(transfer::move(step)));
        if (auto* wait = std::get_if<ConfigurationReadWait>(&step))
            configuration_wait.emplace(*wait);
        return step;
    }
    ConfigurationStep begin_memory_read(ConfigurationQuery query,
                                        std::optional<memory::index_refresh::Request> refresh,
                                        port::Owner<memory::index_refresh::Operation> operation,
                                        std::optional<memory::l3_inventory::SwapStatusQuery> swap) {
        namespace l3 = memory::l3_inventory;
        auto failure = [query](persistence::Failure value) -> ConfigurationStep {
            return ConfigurationReply{
                MemoryInspectionReceipt{query, l3::InspectionFailure{value, std::nullopt}}};
        };
        auto directory = guard->directory();
        if (!directory.valid())
            return failure({persistence::Code::io, errno});
        auto admission = memory_inspection->submit(
            {root, transfer::move(directory), storage_configuration,
             query == ConfigurationQuery::memory_refresh     ? l3::InspectionKind::refresh
             : query == ConfigurationQuery::memory_providers ? l3::InspectionKind::providers
             : memory_swap_query(query)                      ? l3::InspectionKind::swap_status
                                                             : l3::InspectionKind::inventory,
             transfer::move(refresh), transfer::move(operation), transfer::move(swap)});
        if (!admission.failure.ok())
            return failure(admission.failure);
        return ConfigurationReadWait{query, admission.ticket.value, memory_inspection->wake_fd()};
    }
    ConfigurationStep resume_memory_read(ConfigurationReadWake wake) {
        namespace l3 = memory::l3_inventory;
        auto ticket = persistence::JournalNumber{wake.wait.sequence};
        auto query = wake.wait.query;
        auto failure = [query](l3::InspectionFailure value) -> ConfigurationStep {
            return ConfigurationReply{MemoryInspectionReceipt{query, transfer::move(value)}};
        };
        if (wake.system)
            return failure(
                memory_inspection->failed_wait(ticket, wake.system, memory_mutating_query(query)));
        auto received = memory_inspection->take(ticket);
        if (received.ready) {
            if (!received.transport.ok()) {
                if (memory_mutating_query(query))
                    received.transport.extent = persistence::Extent::unknown;
                return failure({received.transport, std::exchange(received.reply, {})});
            }
            return ConfigurationReply{
                MemoryInspectionReceipt{query, std::exchange(received.reply, {})}};
        }
        if (!received.transport.ok())
            return failure(memory_inspection->failed_wait(
                ticket, received.transport.system ? received.transport.system : UV_EIO,
                memory_mutating_query(query)));
        return wake.wait;
    }
    bool admitted() {
        return on_owner() && owner && human && configuration_routes &&
               configuration_routes->admitted();
    }
    bool text_admitted(std::uint64_t ticket) const noexcept {
        return on_owner() && human && text_loan == ticket && !owner && !text_close;
    }
    HumanHostClose close() {
        if (!on_owner())
            return {false, {false, DialogueFault{DialogueCode::wrong_owner}}};
        if (text_loan)
            return {false, {false, DialogueFault{DialogueCode::busy}}};
        if (text_close && !text_close->closed)
            return {false, *text_close};
        // Prove that the whole graph can stop admission before withdrawing any
        // domain. In particular a receipt join may reenter the host while the
        // human session itself is idle.
        if (configuration_routes)
            if (auto refused = configuration_routes->can_close())
                return {false, {false, {}}, {}, {}, transfer::move(refused)};
        if (human && human->consuming())
            return {false, {false, DialogueFault{DialogueCode::busy}}};
        if (owner)
            if (auto refused = owner->close_refusal())
                return {false, {false, *transfer::move(refused)}};
        if (configuration_routes)
            if (auto refused = configuration_routes->close())
                return {false, {false, {}}, {}, {}, transfer::move(refused)};
        if (human && !human->close())
            return {false, {false, {}}};
        if (owner) {
            auto result = owner->close();
            if (!result.closed)
                return {true, transfer::move(result)};
            owner.reset();
        }
        human.reset();
        if (memory_inspection) {
            auto joined = memory_inspection->close();
            if (!joined.ok())
                return {true, {true, {}}, {}, joined};
            memory_inspection.reset();
        }
        // Release both host/offline fences only after the physical owner join.
        return {true, {true, {}}, guard ? guard->close() : RuntimeLeaseCleanup{}};
    }
};
HumanDialogueHost::HumanDialogueHost(Construction) : impl_(storage::try_owner<Impl>()) {}
HumanDialogueHost::~HumanDialogueHost() {
    if (!impl_)
        return;
    auto result = impl_->close();
    if (!result.controls_closed || !result.dialogue.closed || !result.lease.ok() ||
        !result.memory_inspection.ok() || result.configuration_directory)
        std::fputs("native human host cleanup failed\n", stderr);
}
HumanDelivery HumanDialogueHost::consume(DialogueJoiner* joiner, HumanEnvelope input) {
    auto route = input.route;
    if (!impl_->admitted() || impl_->configuration_routes->can_close())
        return {route, HumanFailed{HumanError::not_ready}};
    auto* text = std::get_if<std::string>(&input.input);
    if (!route.scope || !route.request || !text)
        return {route, HumanFailed{HumanError::invalid_input}};
    return {route, impl_->human->consume(impl_->owner.get(), joiner,
                                         HumanLine{std::exchange(*text, {}), route.scope},
                                         &configuration_slot_)};
}
HumanReply HumanDialogueHost::finish_side(DialogueJoiner* joiner, DialogueWait wait) {
    if (!impl_->admitted() || impl_->configuration_routes->can_close())
        return HumanFailed{HumanError::not_ready};
    if (!impl_->owner->side_waiting(wait.ticket, wait.fd))
        return HumanFailed{HumanError::turn, {}, DialogueFault{DialogueCode::stale}};
    ConfigurationJoiner scoped(joiner, &configuration_slot_);
    return human_text_result(
        scoped.finish_side(impl_->owner.get(), DialogueStep(transfer::move(wait))));
}
std::optional<channel::CommandMenu> HumanDialogueHost::cold_command_menu() {
    if (!impl_->admitted())
        return {};
    return impl_->human->command_menu();
}
HumanHostTextTransfer HumanDialogueHost::transfer_text_graph(DialogueJoiner* joiner) {
    if (!impl_->admitted() || impl_->text_loan || impl_->text_close || impl_->human->consuming() ||
        impl_->configuration_routes->can_close())
        return HumanFailed{HumanError::not_ready};
    auto prepared = impl_->human->prepare_text_recipe(impl_->owner.get(), joiner);
    if (std::holds_alternative<HumanFailed>(prepared))
        return std::get<HumanFailed>(transfer::move(prepared));
    if (auto* refused = std::get_if<HumanRefused>(&prepared);
        refused && refused->reason != HumanRefusal::no_active_model)
        return std::get<HumanRefused>(transfer::move(prepared));
    std::optional<DialogueTextRecipe> recipe;
    if (std::holds_alternative<DialogueTextRecipe>(prepared))
        recipe.emplace(std::get<DialogueTextRecipe>(transfer::move(prepared)));
    auto generation = impl_->human->generation();
    if (!generation)
        return HumanFailed{HumanError::not_ready};
    std::array<unsigned char, sizeof(std::uint64_t)> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1)
        return HumanFailed{HumanError::turn_prepare};
    std::uint64_t ticket = 0;
    for (auto byte : bytes)
        ticket = (ticket << 8) | byte;
    if (!ticket)
        return HumanFailed{HumanError::turn_prepare};
    impl_->text_loan.emplace(ticket);
    return HumanHostTextGraph{ticket, generation, std::exchange(impl_->owner, {}),
                              transfer::move(recipe)};
}
bool HumanDialogueHost::join_text_graph(std::uint64_t ticket, DialogueClose value) {
    if (!impl_->on_owner() || !impl_->text_loan || *impl_->text_loan != ticket || impl_->owner ||
        impl_->text_close || impl_->configuration_lease)
        return false;
    impl_->text_loan.reset();
    impl_->text_close.emplace(transfer::move(value));
    return true;
}
AutoProfileResult HumanDialogueHost::text_auto_profile(std::uint64_t ticket,
                                                       AutoProfileInput input) {
    if (!impl_->text_admitted(ticket))
        return DialogueFault{DialogueCode::stale};
    return impl_->human->auto_profile(transfer::move(input));
}
PluginCommandReceipt HumanDialogueHost::publish_text_commands(std::uint64_t ticket,
                                                              PluginCommands update,
                                                              PluginPublishBarrier barrier) {
    if (!impl_->text_admitted(ticket))
        return {execution::GateCode::wrong_ticket};
    return impl_->human->publish_plugin_commands(transfer::move(update), transfer::move(barrier));
}
PluginActionResolution HumanDialogueHost::resolve_text_action(std::uint64_t ticket,
                                                              PluginActionQuery query) const {
    if (!impl_->text_admitted(ticket))
        return execution::GateCode::wrong_ticket;
    return impl_->human->resolve_plugin_action(transfer::move(query));
}
std::optional<channel::CommandMenu> HumanDialogueHost::text_command_menu(std::uint64_t ticket) {
    if (!impl_->text_admitted(ticket))
        return {};
    return impl_->human->command_menu();
}
HumanReply HumanDialogueHost::active_text_panel(std::uint64_t ticket) {
    if (!impl_->text_admitted(ticket))
        return HumanFailed{HumanError::not_ready};
    return impl_->human->active_panel();
}
HumanControlPlan HumanDialogueHost::classify_text_control(std::uint64_t ticket,
                                                          std::string text) const {
    if (!impl_->text_admitted(ticket))
        return {HumanControlRoute::unavailable, {}};
    return impl_->human->classify_control(transfer::move(text));
}
HumanPanelSelection HumanDialogueHost::select_text_panel(std::uint64_t ticket,
                                                         HumanMenuChoice input,
                                                         std::uint64_t scope) {
    if (!impl_->text_admitted(ticket))
        return HumanFailed{HumanError::not_ready};
    return impl_->human->select_panel(transfer::move(input), scope);
}
HumanResidentStep HumanDialogueHost::begin_text_control(std::uint64_t ticket, HumanLine line) {
    if (!impl_->text_admitted(ticket))
        return HumanResidentReply{HumanFailed{HumanError::not_ready}};
    return impl_->human->begin_resident_control(transfer::move(line));
}
HumanResidentStep HumanDialogueHost::begin_text_hot_compact(std::uint64_t ticket,
                                                            m::budget::PaidHotCompact permit) {
    if (!impl_->text_admitted(ticket))
        return HumanResidentReply{HumanFailed{HumanError::not_ready}};
    return impl_->human->begin_resident_hot_compact(transfer::move(permit));
}
HumanResidentStep HumanDialogueHost::resume_text_control(std::uint64_t ticket,
                                                         HumanResidentContinuation next,
                                                         CatalogueControlResult result,
                                                         DialogueEpochResult observed) {
    if (!impl_->text_admitted(ticket))
        return HumanResidentReply{HumanFailed{HumanError::not_ready}, DropDialogueRecipe{}};
    return impl_->human->resume_resident_control(transfer::move(next), transfer::move(result),
                                                 transfer::move(observed));
}
bool HumanDialogueHost::abandon_text_control(std::uint64_t ticket) {
    return impl_->text_admitted(ticket) && impl_->human->abandon_resident_control();
}
bool HumanDialogueHost::retire_text_advice(std::uint64_t ticket, std::uint64_t scope) {
    return impl_->text_admitted(ticket) && impl_->human->retire_resident_advice(scope);
}
std::optional<ConfigurationReply>
HumanDialogueHost::begin_text_memory_effect(std::uint64_t ticket, ConfigurationQuery query,
                                            bool cache_idle, bool joined_pause) {
    namespace l3 = memory::l3_inventory;
    if (!impl_->text_admitted(ticket) || !impl_->configuration_routes ||
        impl_->configuration_lease ||
        (!memory_provider_query(query) && query != ConfigurationQuery::memory_swap_cancel &&
         query != ConfigurationQuery::memory_swap_resume &&
         query != ConfigurationQuery::memory_swap_start))
        return ConfigurationUnavailable{};
    auto route = impl_->configuration_routes->acquire(query);
    if (auto* fault = std::get_if<configuration::Fault>(&route))
        return ConfigurationReply{*fault};
    impl_->configuration_lease.emplace(std::get<configuration::Lease>(transfer::move(route)));
    if (impl_->configuration_lease->domain() != configuration::Domain::memory)
        return impl_->settle_configuration(ConfigurationUnavailable{});
    if (!(joined_pause && query == ConfigurationQuery::memory_swap_cancel) &&
        (!cache_idle || impl_->human->consuming())) {
        if (memory_provider_query(query))
            return impl_->settle_configuration(
                ProviderLifecycleReceipt{ProviderLifecycleCode::refused,
                                         {},
                                         false,
                                         "Native Memory provider lifecycle is busy"});
        return impl_->settle_configuration(MemoryInspectionReceipt{
            query, l3::Outcome{l3::Fault{l3::Stage::swap_job, SQLITE_BUSY}}});
    }
    return {};
}
ConfigurationReply HumanDialogueHost::finish_text_memory_effect(std::uint64_t ticket,
                                                                ConfigurationReply reply) {
    if (!impl_->text_admitted(ticket) || !impl_->configuration_lease ||
        impl_->configuration_lease->domain() != configuration::Domain::memory)
        return ConfigurationUnavailable{};
    return impl_->settle_configuration(transfer::move(reply));
}
std::optional<config::plugins::Roster>
HumanDialogueHost::plugin_declarations(std::uint64_t ticket) const {
    if (!impl_->text_admitted(ticket) || !impl_->plugin_inventory)
        return {};
    return impl_->plugin_inventory->declarations;
}
std::optional<ConfigurationReply>
HumanDialogueHost::begin_text_plugin_inspection(std::uint64_t ticket) {
    if (!impl_->text_admitted(ticket) || !impl_->configuration_routes ||
        impl_->configuration_lease || !impl_->plugin_inventory)
        return ConfigurationUnavailable{};
    auto route = impl_->configuration_routes->acquire(ConfigurationQuery::plugins_inspect);
    if (auto* fault = std::get_if<configuration::Fault>(&route))
        return ConfigurationReply{*fault};
    impl_->configuration_lease.emplace(std::get<configuration::Lease>(transfer::move(route)));
    if (impl_->configuration_lease->domain() != configuration::Domain::plugins)
        return impl_->settle_configuration(ConfigurationUnavailable{});
    if (!physical_admission_current())
        return impl_->settle_configuration(PluginInventoryFailure{{InstalledLanguageStage::root}});
    return {};
}
ConfigurationReply
HumanDialogueHost::finish_text_plugin_inspection(std::uint64_t ticket,
                                                 InstalledRegistryObservation observed) {
    if (!impl_->text_admitted(ticket) || !impl_->configuration_lease || impl_->configuration_wait ||
        impl_->configuration_lease->domain() != configuration::Domain::plugins ||
        impl_->configuration_lease->query() != ConfigurationQuery::plugins_inspect ||
        !impl_->plugin_inventory)
        return ConfigurationUnavailable{};
    if (!physical_admission_current())
        return impl_->settle_configuration(PluginInventoryFailure{{InstalledLanguageStage::root}});
    if (auto* failure = std::get_if<InstalledLanguageFailure>(&observed))
        return impl_->settle_configuration(PluginInventoryFailure{*failure});
    auto result = *impl_->plugin_inventory;
    result.current.emplace(std::get<config::plugins::Roster>(transfer::move(observed)));
    return impl_->settle_configuration(transfer::move(result));
}
ConfigurationStep HumanDialogueHost::begin_text_configuration(
    std::uint64_t ticket, ConfigurationQuery query,
    std::optional<m::cache_configuration::Patch> patch, bool cache_idle,
    std::optional<memory::index_refresh::Request> refresh,
    port::Owner<memory::index_refresh::Operation> operation,
    std::optional<memory::l3_inventory::SwapStatusQuery> swap) {
    if (!impl_->text_admitted(ticket) || !impl_->configuration_routes || impl_->configuration_lease)
        return ConfigurationReply{ConfigurationUnavailable{}};
    auto route = impl_->configuration_routes->acquire(query);
    if (auto* fault = std::get_if<configuration::Fault>(&route))
        return ConfigurationReply{*fault};
    impl_->configuration_lease.emplace(std::get<configuration::Lease>(transfer::move(route)));
    auto domain = impl_->configuration_lease->domain();
    auto work = [this, domain, query, cache_idle](auto patch, auto refresh, auto operation,
                                                  auto swap) -> ConfigurationStep {
        switch (domain) {
        case configuration::Domain::plugins:
            // The common resident supplies the separate joined read-only work
            // receipt. Never substitute the cold declaration snapshot.
            return ConfigurationReply{ConfigurationUnavailable{}};
        case configuration::Domain::identity:
        case configuration::Domain::control:
            if (patch || refresh || operation || swap)
                return ConfigurationReply{ConfigurationUnavailable{}};
            return impl_->human->begin_configuration(query);
        case configuration::Domain::memory:
            if (memory_provider_query(query) || patch || !impl_->memory_inspection ||
                memory_swap_query(query) != bool(swap))
                return ConfigurationReply{ConfigurationUnavailable{}};
            if (swap) {
                const bool pausing = query == ConfigurationQuery::memory_swap_cancel;
                // Only the common background slot can request an idempotent
                // read of an already admitted resume. A fresh resume never
                // enters the ordinary inventory lane.
                const bool active_resume_read =
                    query == ConfigurationQuery::memory_swap_resume &&
                    swap->action == memory::l3_inventory::SwapControl::inspect;
                if (!active_resume_read && (query == ConfigurationQuery::memory_swap_resume ||
                                            query == ConfigurationQuery::memory_swap_start ||
                                            swap_method(swap->action) != query))
                    return ConfigurationReply{ConfigurationUnavailable{}};
                if (pausing) {
                    if (!cache_idle || impl_->human->consuming())
                        return ConfigurationReply{MemoryInspectionReceipt{
                            query, memory::l3_inventory::Outcome{memory::l3_inventory::Fault{
                                       memory::l3_inventory::Stage::swap_job, SQLITE_BUSY}}}};
                    auto now = dialogue_timestamp();
                    if (!now)
                        return ConfigurationReply{ConfigurationUnavailable{}};
                    swap->stamp.assign(*transfer::move(now));
                }
            }
            if (query == ConfigurationQuery::memory_refresh) {
                if (!refresh || refresh->limit < 1 || refresh->limit > 10000)
                    return ConfigurationReply{ConfigurationUnavailable{}};
                // Review and refresh are explicit provider effects; hold the one
                // configuration route and require the resident to be idle.
                if (!cache_idle || impl_->human->consuming())
                    return ConfigurationReply{MemoryInspectionReceipt{
                        query, memory::l3_inventory::Outcome{memory::index_refresh::Receipt{
                                   memory::index_refresh::Code::refused,
                                   {},
                                   {},
                                   "Native memory index refresh is busy"}}}};
                if (!operation)
                    return ConfigurationReply{ConfigurationUnavailable{}};
            } else if (refresh || operation)
                return ConfigurationReply{ConfigurationUnavailable{}};
            return impl_->begin_memory_read(query, transfer::move(refresh),
                                            transfer::move(operation), transfer::move(swap));
        case configuration::Domain::model:
            if (refresh || operation || swap || !patch ||
                (query == ConfigurationQuery::cache_inspect) != patch->empty())
                return ConfigurationReply{ConfigurationUnavailable{}};
            if (!cache_idle || impl_->human->consuming())
                return ConfigurationReply{
                    m::cache_configuration::Receipt{{m::settings::Code::busy}}};
            auto now = patch->empty() ? std::optional<std::string>("") : dialogue_timestamp();
            if (!now)
                return ConfigurationReply{ConfigurationUnavailable{}};
            return m::cache_configuration::Command{*transfer::move(patch), *transfer::move(now)};
        }
        return ConfigurationReply{ConfigurationUnavailable{}};
    };
    return impl_->publish_configuration_step(work(transfer::move(patch), transfer::move(refresh),
                                                  transfer::move(operation), transfer::move(swap)));
}
ConfigurationStep HumanDialogueHost::resume_text_configuration(std::uint64_t ticket,
                                                               ConfigurationReadWake wake) {
    if (!impl_->text_admitted(ticket) || !impl_->configuration_lease ||
        !impl_->configuration_wait || *impl_->configuration_wait != wake.wait ||
        impl_->configuration_lease->query() != wake.wait.query)
        return ConfigurationReply{ConfigurationUnavailable{}};
    auto step = impl_->configuration_lease->domain() == configuration::Domain::identity
                    ? impl_->human->resume_configuration(wake)
                    : impl_->resume_memory_read(wake);
    return impl_->publish_configuration_step(transfer::move(step));
}
ConfigurationReply HumanDialogueHost::finish_text_cache(std::uint64_t ticket,
                                                        CatalogueControlResult result) {
    if (!impl_->text_admitted(ticket) || !impl_->configuration_lease || impl_->configuration_wait ||
        impl_->configuration_lease->domain() != configuration::Domain::model)
        return ConfigurationUnavailable{};
    auto receipt = [](CatalogueControlResult result) -> ConfigurationReply {
        if (auto* step = std::get_if<DialogueStep>(&result)) {
            if (auto* control = std::get_if<DialogueControlReceipt>(step))
                if (std::holds_alternative<m::HostCacheConfigurationObservation>(control->value))
                    return std::get<m::HostCacheConfigurationObservation>(
                        std::get<DialogueControlReceipt>(
                            std::get<DialogueStep>(transfer::move(result)))
                            .value);
            if (auto* fault = std::get_if<DialogueFault>(step))
                return m::cache_configuration::Receipt{{fault->code == DialogueCode::busy
                                                            ? m::settings::Code::busy
                                                            : m::settings::Code::unavailable}};
        }
        auto extent = m::settings::Extent::unknown;
        if (auto* fault = std::get_if<Fault>(&result);
            fault && fault->extent == Extent::not_applied)
            extent = m::settings::Extent::not_applied;
        return m::cache_configuration::Receipt{{m::settings::Code::unavailable, 0, 0, extent}};
    };
    return impl_->settle_configuration(receipt(transfer::move(result)));
}
HumanHostClose HumanDialogueHost::close() {
    return impl_->close();
}
bool HumanDialogueHost::physical_admission_current() const noexcept {
    return impl_->on_owner() && impl_->guard->matches(impl_->root);
}
std::optional<ReviewProviderSelection>
HumanDialogueHost::review_provider_selection() const noexcept {
    if (!impl_->on_owner())
        return {};
    namespace l3 = memory::l3_inventory;
    auto observed = l3::providers(impl_->root, impl_->guard->directory());
    auto* selected = std::get_if<l3::ProviderSnapshot>(&observed);
    if (!selected)
        return {};
    auto const* config = &impl_->storage_configuration;
    return ReviewProviderSelection{
        impl_->root,
        std::exchange(selected->provider, {}),
        std::exchange(selected->generation, {}),
        {config->embedding_ollama_model_name, config->embedding_model_revision,
         config->embedding_text_processing_version, config->embedding_ollama_keep_alive,
         config->embedding_ollama_local_base_url, config->embedding_ollama_remote_base_urls,
         config->embedding_ollama_local_timeout_seconds,
         config->embedding_ollama_remote_timeout_seconds,
         config->embedding_ollama_fallback_cooldown_seconds}};
}
ConfigurationReply HumanDialogueHost::configuration(ConfigurationQuery query,
                                                    IdentityReceiptJoiner* joiner) {
    return read_configuration(query, joiner, {});
}
ConfigurationReply
HumanDialogueHost::memory_swap_status(memory::l3_inventory::SwapStatusQuery query,
                                      IdentityReceiptJoiner* joiner) {
    if (!impl_->admitted())
        return ConfigurationUnavailable{};
    auto method = swap_method(query.action);
    if (method == ConfigurationQuery::memory_swap_resume ||
        method == ConfigurationQuery::memory_swap_start)
        return ConfigurationUnavailable{};
    if (method == ConfigurationQuery::memory_swap_cancel) {
        if (impl_->human->consuming())
            return ConfigurationUnavailable{};
        auto now = dialogue_timestamp();
        if (!now)
            return ConfigurationUnavailable{};
        query.stamp.assign(*transfer::move(now));
    }
    return read_configuration(method, joiner, transfer::move(query));
}
ConfigurationReply
HumanDialogueHost::read_configuration(ConfigurationQuery query, IdentityReceiptJoiner* joiner,
                                      std::optional<memory::l3_inventory::SwapStatusQuery> swap) {
    if (memory_swap_query(query) != bool(swap))
        return ConfigurationUnavailable{};
    if (!impl_->admitted())
        return ConfigurationUnavailable{};
    auto route = impl_->configuration_routes->acquire(query);
    if (auto* fault = std::get_if<configuration::Fault>(&route))
        return *fault;
    auto pin = std::get<configuration::Lease>(transfer::move(route));
    auto invoke =
        [this, joiner, query, domain = pin.domain()](
            std::optional<memory::l3_inventory::SwapStatusQuery> swap) -> ConfigurationReply {
        switch (domain) {
        case configuration::Domain::plugins:
            return ConfigurationUnavailable{};
        case configuration::Domain::identity:
        case configuration::Domain::control:
            return impl_->human->configuration(query, joiner);
        case configuration::Domain::model:
            return ConfigurationUnavailable{}; // cache requires the typed patch port
        case configuration::Domain::memory: {
            if (query == ConfigurationQuery::memory_refresh || memory_provider_query(query))
                return ConfigurationUnavailable{};
            namespace l3 = memory::l3_inventory;
            auto* lane = &*impl_->memory_inspection;
            auto failure = [query](persistence::Failure value) -> ConfigurationReply {
                return MemoryInspectionReceipt{query, l3::InspectionFailure{value, std::nullopt}};
            };
            auto directory = impl_->guard->directory();
            if (!directory.valid())
                return failure({persistence::Code::io, errno});
            auto admission = lane->submit(
                {impl_->root,
                 transfer::move(directory),
                 impl_->storage_configuration,
                 query == ConfigurationQuery::memory_providers ? l3::InspectionKind::providers
                 : memory_swap_query(query)                    ? l3::InspectionKind::swap_status
                                                               : l3::InspectionKind::inventory,
                 {},
                 {},
                 transfer::move(swap)});
            if (!admission.failure.ok())
                return failure(admission.failure);
            for (;;) {
                auto received = lane->take(admission.ticket);
                if (received.ready) {
                    if (!received.transport.ok()) {
                        if (memory_mutating_query(query))
                            received.transport.extent = persistence::Extent::unknown;
                        return MemoryInspectionReceipt{
                            query, l3::InspectionFailure{received.transport,
                                                         std::exchange(received.reply, {})}};
                    }
                    return MemoryInspectionReceipt{query, std::exchange(received.reply, {})};
                }
                if (!received.transport.ok())
                    return MemoryInspectionReceipt{
                        query, lane->failed_wait(
                                   admission.ticket,
                                   received.transport.system ? received.transport.system : UV_EIO,
                                   memory_mutating_query(query))};
                if (auto error = joiner->wait_identity(lane->wake_fd()))
                    return MemoryInspectionReceipt{
                        query,
                        lane->failed_wait(admission.ticket, error, memory_mutating_query(query))};
            }
        }
        }
        return ConfigurationUnavailable{};
    };
    auto result = invoke(transfer::move(swap));
    if (auto fault = impl_->configuration_routes->settle(lease::access::make_rw(pin)))
        return *fault;
    return result;
}

ConfigurationReply HumanDialogueHost::cache_configuration(m::cache_configuration::Patch patch,
                                                          DialogueJoiner* joiner) {
    if (!impl_->admitted())
        return ConfigurationUnavailable{};
    auto route = impl_->configuration_routes->acquire(
        patch.empty() ? ConfigurationQuery::cache_inspect : ConfigurationQuery::cache_configure);
    if (auto* fault = std::get_if<configuration::Fault>(&route))
        return *fault;
    auto pin = std::get<configuration::Lease>(transfer::move(route));
    auto invoke = [this, joiner, domain = pin.domain()](
                      m::cache_configuration::Patch patch) -> ConfigurationReply {
        if (domain != configuration::Domain::model)
            return configuration::Fault{configuration::Stage::binding, kernel::ModuleCode::invalid};
        if (impl_->human->consuming())
            return m::cache_configuration::Receipt{{m::settings::Code::busy}};
        auto now = patch.empty() ? std::optional<std::string>("") : dialogue_timestamp();
        if (!now)
            return ConfigurationUnavailable{};
        auto admission = impl_->owner->control(
            m::cache_configuration::Command{transfer::move(patch), *transfer::move(now)});
        if (auto* fault = std::get_if<DialogueFault>(&admission))
            return m::cache_configuration::Receipt{{fault->code == DialogueCode::busy
                                                        ? m::settings::Code::busy
                                                        : m::settings::Code::unavailable}};
        auto step = joiner->finish(impl_->owner.get(), transfer::move(admission));
        if (step)
            if (auto* result = std::get_if<DialogueControlReceipt>(&*step))
                if (std::holds_alternative<m::HostCacheConfigurationObservation>(result->value))
                    return std::get<m::HostCacheConfigurationObservation>(
                        std::exchange(result->value, {}));
        return m::cache_configuration::Receipt{
            {m::settings::Code::unavailable, 0, 0, m::settings::Extent::unknown}};
    };
    auto result = invoke(transfer::move(patch));
    if (auto fault = impl_->configuration_routes->settle(lease::access::make_rw(pin)))
        return *fault;
    return result;
}

struct HumanDialogueHost::Impl::Startup {
    std::unique_ptr<HumanDialogueHost> host;
    HumanHostStartup prepare(std::string root, std::optional<std::string> manifest,
                             DialogueJoiner* joiner, Channels channels, Session session,
                             std::optional<RuntimeRootLease> admitted,
                             std::optional<InstalledOwnerRoster> installed);
};
HumanHostStartup HumanDialogueHost::open(std::string root, std::optional<std::string> manifest,
                                         DialogueJoiner* joiner) {
    return open(transfer::move(root), transfer::move(manifest), joiner, false);
}
HumanHostStartup HumanDialogueHost::open(std::string root, std::optional<std::string> manifest,
                                         DialogueJoiner* joiner, bool stream) {
    return open(transfer::move(root), transfer::move(manifest), joiner,
                Channels{channel::LocalMountMode::recovery,
                         {},
                         channel::ExternalProviderSource::declared_manifest},
                Session{stream, false, {}}, {}, {});
}
HumanHostStartup HumanDialogueHost::open(std::string root, std::optional<std::string> manifest,
                                         DialogueJoiner* joiner, Channels channels, Session session,
                                         std::optional<RuntimeRootLease> admitted,
                                         std::optional<InstalledOwnerRoster> installed) {
    Impl::Startup startup{storage::try_owner<HumanDialogueHost>(Construction{})};
    return startup.prepare(transfer::move(root), transfer::move(manifest), joiner,
                           transfer::move(channels), transfer::move(session),
                           transfer::move(admitted), transfer::move(installed));
}
HumanHostStartup
HumanDialogueHost::Impl::Startup::prepare(std::string root, std::optional<std::string> manifest,
                                          DialogueJoiner* joiner, Channels channels,
                                          Session session, std::optional<RuntimeRootLease> admitted,
                                          std::optional<InstalledOwnerRoster> installed) {
    if (!host || !host->impl_)
        return HumanStartupFailure{HumanStartupStage::allocation,
                                   p::Failure{p::Code::unavailable, ENOMEM}};
    auto* impl = host->impl_.get();
    const auto cache_control = installed ? installed->cache_control : CacheControlMount::configured;
    using Stage = HumanStartupStage;
    auto fail = [impl](Stage stage, HumanStartupEvidence evidence) -> HumanHostStartup {
        return HumanStartupFailure{stage, transfer::move(evidence), impl->close()};
    };
    const bool preadmitted = admitted.has_value();
    if (preadmitted)
        impl->guard.emplace(*transfer::move(admitted));
    std::error_code ec;
    root.assign(std::filesystem::canonical(root, ec).string());
    if (ec || !std::filesystem::is_directory(root, ec) || ec)
        return fail(Stage::root, {});
    if (preadmitted) {
        if (!impl->guard->matches(root))
            return fail(Stage::root_lock, RuntimeLeaseFailure{RuntimeLeaseCode::replaced, 0});
    } else {
        auto lease = RuntimeRootLease::acquire(root);
        if (std::holds_alternative<RuntimeLeaseFailure>(lease))
            return fail(Stage::root_lock, std::get<RuntimeLeaseFailure>(transfer::move(lease)));
        impl->guard.emplace(std::get<RuntimeRootLease>(transfer::move(lease)));
    }
    if (auto migration = impl->guard->endpoint_migration_fence())
        return fail(Stage::endpoint_migration, *migration);
    auto artifact_state = plugin_storage_root(root, "artifact");
    if (!artifact_state)
        return fail(Stage::database, {});
    auto db = root + "/pal.sqlite3";
    if (!std::filesystem::is_regular_file(db, ec) || ec)
        return fail(Stage::database, {});
    std::optional<channel::ConfiguredChannelPlan> configured;
    if (channels.mode == channel::LocalMountMode::configured) {
        std::optional<channel::InstalledChannelRoster> roster;
        if (installed)
            roster.emplace(lease::access::make_ro(std::as_const(installed->declarations)));
        auto selection = channel::configured_local_endpoint(
            root, std::exchange(channels.external, {}), channels.source, transfer::move(roster));
        if (auto* refusal = std::get_if<channel::LocalSelectionFailure>(&selection))
            return fail(Stage::configured_channel, *refusal);
        configured.emplace(std::get<channel::ConfiguredChannelPlan>(transfer::move(selection)));
    }
    std::optional<Deployment> spec;
    if (manifest) {
        if (manifest->empty())
            return fail(Stage::deployment, {});
        manifest->assign(std::filesystem::absolute(*manifest, ec).lexically_normal().string());
        if (ec)
            return fail(Stage::deployment, {});
        auto declared = deployment(*manifest);
        if (!declared)
            return fail(Stage::deployment, {});
        spec.emplace(*transfer::move(declared));
        if (installed && spec->modules != installed->passive.modules)
            return fail(Stage::deployment, {});
    } else {
        auto loaded = read_native_bundle();
        if (std::holds_alternative<BundleFailure>(loaded))
            return fail(Stage::deployment, std::get<BundleFailure>(transfer::move(loaded)));
        // The built-in bundle declares its actual supported passive owners.
        // Never infer a module graph from durable checkpoint data.
        spec.emplace(Deployment{{},
                                std::get<BundleInventory>(transfer::move(loaded)).query,
                                installed ? std::exchange(installed->passive.modules, {})
                                          : installed_passive_roster()});
    }
    config::Owner config_owner(root + "/config.toml");
    auto configuration = config_owner.dialogue();
    auto* cfg = std::get_if<config::DialogueConfig>(&configuration);
    if (!cfg)
        return fail(Stage::configuration,
                    std::get<config::DialogueConfigFailure>(transfer::move(configuration)));
    auto* user = getpwuid(getuid());
    char hostname[256]{};
    if (!user || !user->pw_name || gethostname(hostname, sizeof(hostname)) ||
        hostname[sizeof(hostname) - 1])
        return fail(Stage::identity, {});
    std::string username(user->pw_name);
    std::vector<std::string> shapes;
    for (auto item = spec->query.shapes.cbegin(); item != spec->query.shapes.cend(); ++item)
        shapes.push_back(item->identity);
    port::Owner<HumanModelRefreshSource> refresh =
        manifest ? port::create<HumanModelRefreshSource, ManifestModelRefreshSource>(
                       *manifest, spec->system, spec->modules, cfg->recovery_attempts)
                 : port::create<HumanModelRefreshSource, BundleModelRefreshSource>(
                       spec->query, cfg->recovery_attempts);
    if (!refresh)
        return fail(Stage::allocation, p::Failure{p::Code::unavailable, ENOMEM});
    impl->human.emplace(HumanSessionOptions{
        cfg->fallback_output, cfg->context_margin, cfg->request_ms, cfg->compact_ms, session.stream,
        session.review, cache_control, std::exchange(session.tool_guidance, {})});
    if (!impl->human->configure_identity(db, std::exchange(spec->system, {})))
        return fail(Stage::identity_profile, {});
    auto key = p::runtime_key::resolve(root, p::runtime_key::Policy::create_if_pristine);
    if (!key.failure.ok() || !key.key)
        return fail(Stage::key, key.failure);
    auto graph = storage::try_owner<DialogueOwner>(
        root, *transfer::move(key).key,
        ColdRestoreInput{
            {"pal:resident", std::exchange(spec->modules, {}), p::manifest::Mode::compile, {}, {}},
            transfer::move(shapes),
            "",
            installed  ? ColdRosterUpgrade::declared_passive_v2
            : manifest ? ColdRosterUpgrade::none
                       : ColdRosterUpgrade::passive_execution_v2,
            PassiveArtifactDatabase{(*artifact_state / "pal.sqlite3").string()}},
        4u);
    if (!graph)
        return fail(Stage::allocation, p::Failure{p::Code::unavailable, ENOMEM});
    lease::access::make_rw(impl->owner).assign(transfer::move(graph));
    auto* owner = impl->owner.get();
    auto started = joiner->finish(owner, owner->start());
    if (!started)
        return fail(Stage::restore_wait, {});
    if (std::holds_alternative<DialogueFault>(*started))
        return fail(Stage::restore, std::get<DialogueFault>(*transfer::move(started)));
    if (!std::holds_alternative<DialogueStarted>(*started))
        return fail(Stage::restore, {});
    auto observed_epoch = owner->epoch();
    auto* initial_epoch = std::get_if<prompt::EpochObservation>(&observed_epoch);
    if (!initial_epoch)
        return fail(Stage::epoch, std::get<DialogueFault>(transfer::move(observed_epoch)));
    if (!impl->human->initialize_identity(initial_epoch->cold(), joiner->receipts()))
        return fail(Stage::identity_profile, {});
    auto access = owner->configure_secret_store({root, transfer::move(username), hostname});
    auto* closed = std::get_if<m::CloseResult>(&access);
    if (!closed)
        return fail(Stage::secret_store, std::get<DialogueFault>(transfer::move(access)));
    if (!std::holds_alternative<m::Joined>(*closed))
        return fail(Stage::secret_store, std::get<m::CloseResult>(transfer::move(access)));
    auto settings =
        joiner->finish(owner, owner->control(m::settings::Configure{transfer::move(db)}));
    if (!settings)
        return fail(Stage::settings, {});
    if (std::holds_alternative<DialogueFault>(*settings))
        return fail(Stage::settings, std::get<DialogueFault>(*transfer::move(settings)));
    auto* setting_receipt = std::get_if<DialogueControlReceipt>(&*settings);
    if (!setting_receipt)
        return fail(Stage::settings, {});
    if (!std::holds_alternative<m::settings::Reply>(setting_receipt->value) ||
        !std::get<m::settings::Reply>(setting_receipt->value))
        return fail(Stage::settings, std::get<DialogueControlReceipt>(*transfer::move(settings)));
    spec->query.default_recovery_attempts = cfg->recovery_attempts;
    auto committed = owner->configure_persisted({0, std::exchange(spec->query, {})});
    auto* catalogue = std::get_if<m::HostPersistedCatalogueReceipt>(&committed);
    if (!catalogue)
        return fail(Stage::catalogue, std::get<DialogueFault>(transfer::move(committed)));
    auto* published = std::get_if<m::HostCatalogReceipt>(catalogue);
    if (!published || published->code != m::HostCatalogCode::ok)
        return fail(Stage::catalogue,
                    std::get<m::HostPersistedCatalogueReceipt>(transfer::move(committed)));
    auto generation = published->generation;
    auto now = dialogue_timestamp();
    if (!now)
        return fail(Stage::timestamp, {});
    auto capture = joiner->finish(
        owner, owner->control(m::HostCatalogueSettingsQuery{generation, false, *now}));
    if (!capture)
        return fail(Stage::selection, {});
    if (std::holds_alternative<DialogueFault>(*capture))
        return fail(Stage::selection, std::get<DialogueFault>(*transfer::move(capture)));
    auto* receipt = std::get_if<DialogueControlReceipt>(&*capture);
    if (!receipt)
        return fail(Stage::selection, {});
    auto* captured = std::get_if<m::HostCatalogueSettingsReceipt>(&receipt->value);
    if (!captured || captured->code != m::HostCatalogCode::ok || !captured->setting.view ||
        !captured->setting.storage || captured->setting.rejected_declaration)
        return fail(Stage::selection, std::get<DialogueControlReceipt>(*transfer::move(capture)));
    impl->root.assign(root);
    lease::access::make_rw(impl->storage_configuration).assign(config_owner.value());
    impl->memory_inspection.emplace();
    if (auto status = impl->memory_inspection->status(); !status.ok())
        return fail(Stage::memory_inspection, status);
    if (!impl->human->configure_refresh(transfer::move(refresh)) ||
        !impl->human->activate(generation))
        return fail(Stage::control_routes, {});
    using Q = ConfigurationQuery;
    using D = configuration::Domain;
    std::vector<configuration::Declaration> declarations{
        {D::identity, {Q::identity_inspect, Q::identity_refresh}},
        {D::control, {Q::control_inspect}},
        {D::memory,
         {Q::memory_providers, Q::memory_inspect, Q::memory_refresh, Q::memory_swap_status,
          Q::memory_swap_cancel, Q::memory_swap_resume, Q::memory_swap_start, Q::memory_attach,
          Q::memory_detach}}};
    if (cache_control == CacheControlMount::configured)
        declarations.push_back({D::model, {Q::cache_inspect, Q::cache_configure}});
    if (installed) {
        std::vector<PluginBinding> bindings;
        auto inventory = std::exchange(installed->declarations, {});
        for (auto row = inventory.rows.cbegin(); row != inventory.rows.cend(); ++row) {
            auto const* plugin = &row->manifest;
            if (!row->enabled || row->removal_pending ||
                plugin->source != config::plugins::Source::first_party)
                continue;
            if (plugin->id == "checklist")
                bindings.push_back({plugin->id,
                                    plugin->version,
                                    plugin->module,
                                    PluginFacet::checklist_state,
                                    {},
                                    0,
                                    true});
            else if (plugin->id == "cache_reminder" &&
                     cache_control == CacheControlMount::configured)
                bindings.push_back({plugin->id,
                                    plugin->version,
                                    plugin->module,
                                    PluginFacet::cache_control,
                                    {},
                                    0,
                                    true});
        }
        impl->plugin_inventory.emplace(
            PluginInventoryReceipt{transfer::move(inventory), transfer::move(bindings)});
        declarations.push_back({D::plugins, {Q::plugins_inspect}});
    }
    auto routes = configuration::Directory::build(transfer::move(declarations), cache_control,
                                                  installed.has_value());
    if (auto* refused = std::get_if<configuration::Fault>(&routes))
        return fail(Stage::configuration_directory, *refused);
    lease::access::make_rw(impl->configuration_routes)
        .assign(std::get<std::unique_ptr<configuration::Directory>>(transfer::move(routes)));
    auto selection = std::get<DialogueControlReceipt>(*transfer::move(capture));
    return HumanHostReady{
        std::exchange(host, {}), std::get<DialogueStarted>(*transfer::move(started)),
        std::get<m::HostCatalogueSettingsReceipt>(transfer::move(selection).value),
        transfer::move(root), transfer::move(configured)};
}
}
