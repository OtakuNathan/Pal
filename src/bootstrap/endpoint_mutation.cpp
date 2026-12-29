#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "runtime_root_lease.hpp"
#include "../model/endpoint_mutation.hpp"
#ifdef PAL_NATIVE_DIALOGUE
#include "../model/endpoint_insert.hpp"
#include "../model/endpoint_presentation.hpp"
#include "../model/endpoint_replace.hpp"
#include "bundle_deployment.hpp"
#include "endpoint_history_guard.hpp"
#include "endpoint_role_lease.hpp"
#include "plugin_storage.hpp"
#include "endpoint_role_history.hpp"
#include "pal_native/cold_endpoint_policy.hpp"
#include "pal_native/runtime_config.hpp"
#endif
#include "../persistence/legacy_display.hpp"
#include <cstdio>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
namespace e = model::endpoints;
namespace s = model::settings;
using Json = nlohmann::ordered_json;
int error(std::string_view stage, int code, int system, s::Extent extent,
          RuntimeLeaseCleanup cleanup, int directory_cleanup) {
    auto output = Json{{"status", "error"},
                       {"stage", stage},
                       {"code", code},
                       {"system", system},
                       {"extent", static_cast<int>(extent)},
                       {"package_cleanup", cleanup.package},
                       {"root_cleanup", cleanup.root},
                       {"directory_cleanup", directory_cleanup}}
                      .dump();
    stdio::line(stderr, {"pal-native llm: ", output.c_str()});
    return 2;
}
int error(std::string_view stage, int code, int system, s::Extent extent) {
    return error(stage, code, system, transfer::move(extent), {}, 0);
}

int error(std::string_view stage, int code, int system, s::Extent extent,
          RuntimeLeaseCleanup cleanup) {
    return error(stage, code, system, transfer::move(extent), transfer::move(cleanup), 0);
}

int erase_error(e::EraseFault fault, RuntimeLeaseCleanup cleanup) {
    static constexpr std::string_view stages[] = {
        "input",   "open",     "begin",  "schema",       "catalogue", "active",
        "missing", "endpoint", "effort", "clear_active", "commit"};
    auto output = Json{{"status", "error"},
                       {"stage", stages[static_cast<unsigned>(fault.stage)]},
                       {"storage_code", static_cast<int>(fault.storage.code)},
                       {"sqlite_code", fault.storage.sqlite_code},
                       {"cleanup_code", fault.storage.cleanup_code},
                       {"extent", static_cast<int>(fault.storage.extent)},
                       {"package_cleanup", cleanup.package},
                       {"root_cleanup", cleanup.root}}
                      .dump();
    stdio::line(stderr, {"pal-native llm: ", output.c_str()});
    return 2;
}
#ifdef PAL_NATIVE_DIALOGUE
int bundle_error(std::string_view stage, BundleFailure fault, RuntimeLeaseCleanup cleanup) {
    auto report = Json{{"status", "error"},
                       {"stage", stage},
                       {"code", static_cast<int>(fault.code)},
                       {"system", fault.system},
                       {"image_cleanup", fault.image_cleanup},
                       {"directory_cleanup", fault.directory_cleanup},
                       {"extent", static_cast<int>(s::Extent::not_applied)},
                       {"package_cleanup", cleanup.package},
                       {"root_cleanup", cleanup.root}}
                      .dump();
    stdio::line(stderr, {"pal-native llm: ", report.c_str()});
    return 2;
}
#endif
}
int erase_endpoint(std::string root, std::string input) {
    auto endpoint = text::strip(transfer::move(input));
    if (endpoint.empty() || !ir::valid_utf8(endpoint) || endpoint.find('\0') != endpoint.npos)
        return error("input", 1, 0, s::Extent::not_applied);
    // The legacy human acknowledgement uses Python repr for the identity.
    // Prepare it before opening the write transaction, using the shared
    // legacy display encoder's quoted nested string representation.
    auto quoted = persistence::legacy_display::display(Json::array({endpoint}).dump());
    if (!quoted || quoted->size() < 2 || quoted->front() != '[' || quoted->back() != ']')
        return error("input", 1, 0, s::Extent::not_applied);
    auto label = quoted->substr(1, quoted->size() - 2);
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec) || ec)
        return error("root", 1, ec.value(), s::Extent::not_applied);
    auto database = directory / "pal.sqlite3";
    if (!std::filesystem::is_regular_file(database, ec) || ec)
        return error("database", 1, ec.value(), s::Extent::not_applied);
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
        return error("root_lock", static_cast<int>(fault->code), fault->system,
                     s::Extent::not_applied, fault->cleanup, fault->directory_cleanup);
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    if (auto marker = lease.endpoint_migration_fence())
        return error("endpoint_migration", static_cast<int>(marker->code), marker->system,
                     s::Extent::not_applied, lease.close());
    auto outcome = e::erase_persisted(database.string(), transfer::move(endpoint));
    auto cleanup = lease.close();
    if (std::holds_alternative<e::EraseFault>(outcome))
        return erase_error(std::get<e::EraseFault>(transfer::move(outcome)), cleanup);
    auto receipt = std::get<e::EraseReceipt>(transfer::move(outcome));
    if (!cleanup.ok())
        return error("lease_close", 1, 0, receipt.storage.extent, cleanup);
    std::string output =
        "LLM endpoint " + label + " deleted. Stored credential material was preserved.\n";
    if (receipt.active_cleared)
        output +=
            "The active endpoint was cleared. Select another endpoint explicitly with /model.\n";
    // This standalone command holds the offline lease. The existing live
    // control route remains separate; no model is activated by this write.
    output +=
        "A running Pal can load the change with /refresh_llm_endpoint; a new process loads it automatically.\n";
    if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
        std::fflush(stdout) == EOF)
        return error("output", 1, errno, receipt.storage.extent);
    return 0;
}
#ifdef PAL_NATIVE_DIALOGUE
int update_endpoint_presentation(std::string root, std::string input, e::PresentationPatch patch) {
    auto endpoint = text::strip(transfer::move(input));
    if (endpoint.empty() || !ir::valid_utf8(endpoint) || !e::valid_presentation(&patch))
        return error("input", 1, 0, s::Extent::not_applied);
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec) || ec)
        return error("root", 1, ec.value(), s::Extent::not_applied);
    auto database = directory / "pal.sqlite3";
    if (!std::filesystem::is_regular_file(database, ec) || ec)
        return error("database", 1, ec.value(), s::Extent::not_applied);
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
        return error("root_lock", static_cast<int>(fault->code), fault->system,
                     s::Extent::not_applied, fault->cleanup, fault->directory_cleanup);
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    if (auto marker = lease.endpoint_migration_fence())
        return error("endpoint_migration", static_cast<int>(marker->code), marker->system,
                     s::Extent::not_applied, lease.close());
    auto outcome =
        e::update_presentation(database.string(), transfer::move(endpoint), transfer::move(patch));
    auto cleanup = lease.close();
    if (auto* fault = std::get_if<e::PresentationFault>(&outcome)) {
        static constexpr std::string_view stages[] = {"input",   "open",     "begin",  "catalogue",
                                                      "missing", "endpoint", "verify", "commit"};
        auto output = Json{{"status", "error"},
                           {"stage", stages[static_cast<unsigned>(fault->stage)]},
                           {"storage_code", static_cast<int>(fault->storage.code)},
                           {"sqlite_code", fault->storage.sqlite_code},
                           {"cleanup_code", fault->storage.cleanup_code},
                           {"extent", static_cast<int>(fault->storage.extent)},
                           {"package_cleanup", cleanup.package},
                           {"root_cleanup", cleanup.root}}
                          .dump();
        stdio::line(stderr, {"pal-native llm: ", output.c_str()});
        return 2;
    }
    auto receipt = std::get<e::PresentationReceipt>(transfer::move(outcome));
    if (!cleanup.ok())
        return error("lease_close", 1, 0, receipt.storage.extent, cleanup);
    constexpr std::string_view output =
        "LLM endpoint presentation updated. Wire declaration, persisted active selection and stored credentials were unchanged.\n";
    if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
        std::fflush(stdout) == EOF)
        return error("output", 1, errno, receipt.storage.extent);
    return 0;
}
enum class EndpointDeclarationOp { insert, inspect_replacement, replace, inspect_binding, bind };
// The only material supplied for a first binding is the identity, the
// expected shape and the explicit image contract. The offline owner
// supplies the complete source row under the same lease as replacement.
struct FirstBinding {
    std::string endpoint, shape, image;
};
static std::optional<FirstBinding> parse_binding(std::string data) {
    auto split = ir::split_json_object_strict(data);
    auto* members = std::get_if<ir::JsonObjectMembers>(&split);
    if (!members || members->size() != 3)
        return {};
    FirstBinding binding;
    for (auto item = (*members).begin(); item != (*members).end(); ++item) {
        if (item->key == "endpoint_id") {
            if (!e::insert_detail::scalar(item->value, &binding.endpoint))
                return {};
        } else if (item->key == "wire_shape") {
            if (!e::insert_detail::scalar(item->value, &binding.shape))
                return {};
        } else if (item->key == "native_model") {
            auto image = ir::split_json_object_strict(item->value);
            if (!std::holds_alternative<ir::JsonObjectMembers>(image))
                return {};
            binding.image.assign(std::exchange(item->value, {}));
        } else
            return {};
    }
    if (binding.endpoint.empty() || binding.shape.empty() || binding.image.empty())
        return {};
    return binding;
}
static std::optional<e::Row> bind_existing(e::Row row, FirstBinding binding) {
    if (row.endpoint_id != binding.endpoint || row.wire_shape != binding.shape)
        return {};
    auto split = ir::split_json_object_strict(row.capabilities_blob);
    auto* members = std::get_if<ir::JsonObjectMembers>(&split);
    if (!members ||
        std::ranges::find(*members, "native_model", &ir::JsonObjectMember::key) != members->end())
        return {};
    // Keep every predecessor token, including unbounded integer lexemes.
    auto end = row.capabilities_blob.rfind('}');
    if (end == std::string::npos)
        return {};
    row.capabilities_blob.insert(end, (members->empty() ? std::string{} : std::string(",")) +
                                          "\"native_model\":" + binding.image);
    return row;
}
struct EndpointReplacementOwner {
    static int finish(std::filesystem::path directory, std::filesystem::path database,
                      RuntimeRootLease lease, model::ColdEndpointTransition plan, bool mutate) {
        std::vector<std::string> conflicts;
        std::uint64_t sequence = 0;
        bool unverified_roles = false, role_history_checked = false;
        auto task_root = plugin_storage_root(directory, "bunshin");
        if (!task_root)
            return error("role_storage", 1, 0, s::Extent::not_applied, lease.close());
        std::vector<std::string> role_conflicts;
        std::optional<RoleHistoryFailure> role_failure;
        std::optional<RoleQuiescence> role_quiescence;
        // Hold the same lifecycle fence through the actual catalogue writer.
        std::optional<RoleLifecycleLease> role;
        if (plan.route_changed) {
            auto retained = read_endpoint_history(directory.string());
            if (!retained) {
                auto cleanup = lease.close();
                auto report = Json{{"status", "error"},
                                   {"stage", "resident_history"},
                                   {"code", static_cast<int>(retained.code)},
                                   {"journal_code", static_cast<int>(retained.journal.code)},
                                   {"system", retained.journal.system},
                                   {"journal_cleanup", retained.journal.cleanup},
                                   {"extent", static_cast<int>(s::Extent::not_applied)},
                                   {"package_cleanup", cleanup.package},
                                   {"root_cleanup", cleanup.root}}
                                  .dump();
                stdio::line(stderr, {"pal-native llm: ", report.c_str()});
                return 2;
            }
            sequence = retained.sequence;
            for (auto affected = plan.affected.cbegin(); affected != plan.affected.cend();
                 ++affected)
                if (retained.bindings.contains(*affected))
                    conflicts.push_back(*affected);
            auto absent = [](std::filesystem::file_status status, std::error_code error) {
                return status.type() == std::filesystem::file_type::not_found &&
                       (!error || error == std::errc::no_such_file_or_directory);
            };
            std::error_code role_error, marker_error;
            auto role_status =
                std::filesystem::symlink_status(*task_root / "data/bunshin", role_error);
            auto marker = std::filesystem::symlink_status(
                *task_root / "data/.bunshin-archive-cutover.json", marker_error);
            auto pending_cutover = !absent(marker, marker_error);
            unverified_roles = !absent(role_status, role_error) || pending_cutover;
            if (pending_cutover) {
                role_failure.emplace(
                    RoleHistoryFailure{RoleHistoryCode::quiescence, marker_error.value()});
                role_quiescence.emplace(RoleQuiescence::unverified);
            } else if (unverified_roles && std::filesystem::is_directory(role_status) &&
                       !role_error) {
                auto acquired = RoleLifecycleLease::acquire(*task_root, RoleLeaseUse::observation);
                if (auto* failure = std::get_if<RoleLeaseFailure>(&acquired)) {
                    role_failure.emplace(
                        RoleHistoryFailure{RoleHistoryCode::database, failure->system});
                    role_quiescence.emplace(RoleQuiescence::unverified);
                } else {
                    role.emplace(std::get<RoleLifecycleLease>(transfer::move(acquired)));
                    role_quiescence.emplace(observe_role_publications(*task_root));
                    if (*role_quiescence != RoleQuiescence::stopped)
                        role_failure.emplace(RoleHistoryFailure{RoleHistoryCode::quiescence});
                    else {
                        auto observed = inspect_role_history(*task_root);
                        if (auto* failure = std::get_if<RoleHistoryFailure>(&observed)) {
                            role_failure.emplace(*failure);
                            role_quiescence.emplace(RoleQuiescence::unverified);
                        } else {
                            auto receipt = std::get<RoleHistoryReceipt>(transfer::move(observed));
                            role_history_checked = true;
                            for (auto affected = plan.affected.cbegin();
                                 affected != plan.affected.cend(); ++affected)
                                if (receipt.bindings.contains(*affected))
                                    role_conflicts.push_back(*affected);
                            for (auto group : transfer::Drain{transfer::move(receipt).groups}) {
                                auto state = observe_role_group(transfer::move(group));
                                if (state == RoleQuiescence::live) {
                                    role_quiescence.emplace(state);
                                    break;
                                }
                                if (state == RoleQuiescence::unverified)
                                    role_quiescence.emplace(state);
                            }
                            unverified_roles = *role_quiescence != RoleQuiescence::stopped;
                            if (unverified_roles)
                                role_failure.emplace(
                                    RoleHistoryFailure{RoleHistoryCode::quiescence,
                                                       static_cast<int>(*role_quiescence)});
                        }
                    }
                }
            } else if (unverified_roles) {
                role_failure.emplace(
                    RoleHistoryFailure{RoleHistoryCode::database, role_error.value()});
                role_quiescence.emplace(RoleQuiescence::unverified);
            }
        }
        auto blocked = !conflicts.empty() || !role_conflicts.empty() || unverified_roles;
        if (mutate && !blocked) {
            if (plan.route_changed && !role) {
                auto acquired = RoleLifecycleLease::acquire(*task_root, RoleLeaseUse::absence);
                if (auto* fault = std::get_if<RoleLeaseFailure>(&acquired)) {
                    auto cleanup = lease.close();
                    auto report = Json{{"status", "error"},
                                       {"stage", "role_history"},
                                       {"code", static_cast<int>(fault->code)},
                                       {"system", fault->system},
                                       {"role_cleanup", fault->cleanup},
                                       {"extent", static_cast<int>(s::Extent::not_applied)},
                                       {"package_cleanup", cleanup.package},
                                       {"root_cleanup", cleanup.root}}
                                      .dump();
                    stdio::line(stderr, {"pal-native llm: ", report.c_str()});
                    return 2;
                }
                role.emplace(std::get<RoleLifecycleLease>(transfer::move(acquired)));
            }
            // The exact predecessor row is compared inside the writer transaction.
            // No prior diagnostic receipt can construct this admission.
            auto outcome = e::replace_persisted(database.string(),
                                                e::ReplacementAdmission(transfer::move(plan)));
            auto role_cleanup = role ? role->close() : 0;
            auto cleanup = lease.close();
            if (auto* fault = std::get_if<e::ReplacementFault>(&outcome)) {
                static constexpr std::string_view stages[] = {"input",     "open",    "begin",
                                                              "catalogue", "missing", "stale",
                                                              "endpoint",  "verify",  "commit"};
                auto report = Json{{"status", "error"},
                                   {"stage", stages[static_cast<unsigned>(fault->stage)]},
                                   {"storage_code", static_cast<int>(fault->storage.code)},
                                   {"sqlite_code", fault->storage.sqlite_code},
                                   {"cleanup_code", fault->storage.cleanup_code},
                                   {"extent", static_cast<int>(fault->storage.extent)},
                                   {"role_cleanup", role_cleanup},
                                   {"package_cleanup", cleanup.package},
                                   {"root_cleanup", cleanup.root}}
                                  .dump();
                stdio::line(stderr, {"pal-native llm: ", report.c_str()});
                return 2;
            }
            auto receipt = std::get<e::ReplacementReceipt>(transfer::move(outcome));
            if (role_cleanup || !cleanup.ok())
                return error("lease_close", 1, role_cleanup, receipt.storage.extent, cleanup);
            constexpr std::string_view output =
                "LLM endpoint declaration replaced. Active selection and stored credentials were unchanged.\n"
                "Model declaration policy admitted; runtime access and binding are not verified by this operation.\n";
            if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
                std::fflush(stdout) == EOF)
                return error("output", 1, errno, receipt.storage.extent);
            return 0;
        }
        if (role) {
            if (auto cleanup = role->close()) {
                role_history_checked = false;
                unverified_roles = true;
                blocked = true;
                role_quiescence.emplace(RoleQuiescence::unverified);
                role_failure.emplace(RoleHistoryFailure{RoleHistoryCode::database, cleanup});
            }
        }
        auto cleanup = lease.close();
        if (!cleanup.ok())
            return error("lease_close", 1, 0, s::Extent::not_applied, cleanup);
        auto output =
            Json{{"status", blocked ? "blocked" : "observed"},
                 {"route_changed", plan.route_changed},
                 {"resident_history_checked", plan.route_changed},
                 {"resident_sequence", sequence},
                 {"conflicts", transfer::move(conflicts)},
                 {"role_history_unverified", unverified_roles},
                 {"role_history_checked", role_history_checked},
                 {"role_conflicts", transfer::move(role_conflicts)},
                 {"role_history_code",
                  static_cast<int>(role_failure ? role_failure->code : RoleHistoryCode::ok)},
                 {"role_history_system", role_failure ? role_failure->system : 0},
                 {"role_quiescence", !role_quiescence                              ? "not_required"
                                     : *role_quiescence == RoleQuiescence::stopped ? "stopped"
                                     : *role_quiescence == RoleQuiescence::live    ? "live"
                                                                                   : "unverified"},
                 {"extent", static_cast<int>(s::Extent::not_applied)}}
                .dump();
        output.push_back('\n');
        if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
            std::fflush(stdout) == EOF)
            return error("output", 1, errno, s::Extent::not_applied);
        return blocked ? 2 : 0;
    }
};

struct EndpointInitialSelectionOwner {
    static std::optional<e::InitialSelectionAdmission> admit(std::string endpoint, bool enabled,
                                                             EndpointHistoryReceipt history) {
        if (!enabled || !history || history.sequence != 0)
            return {};
        return e::InitialSelectionAdmission(transfer::move(endpoint));
    }
};
static int endpoint_declaration(std::string root, std::string declaration,
                                EndpointDeclarationOp operation, bool initial_selection) {
    constexpr std::size_t limit = 1024 * 1024;
    if (declaration.empty() || declaration.find('\0') != declaration.npos)
        return error("input", 1, 0, s::Extent::not_applied);
    persistence::Descriptor file(::pal::native_v1::posix::open_file(
        declaration.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat info{};
    if (!file.valid() || ::fstat(file.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) > limit)
        return error("input", 1, 0, s::Extent::not_applied);
    std::string data;
    data.reserve(static_cast<std::size_t>(info.st_size));
    char buffer[4096];
    for (;;) {
        auto count = ::read(file.get(), buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 || static_cast<std::size_t>(count) > limit - data.size())
            return error("input", 1, 0, s::Extent::not_applied);
        if (!count)
            break;
        data.append(buffer, static_cast<std::size_t>(count));
    }
    if (auto code = file.close())
        return error("input_close", 1, code, s::Extent::not_applied);
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec) || ec)
        return error("root", 1, ec.value(), s::Extent::not_applied);
    auto database = directory / "pal.sqlite3";
    if (!std::filesystem::is_regular_file(database, ec) || ec)
        return error("database", 1, ec.value(), s::Extent::not_applied);
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
        return error("root_lock", static_cast<int>(fault->code), fault->system,
                     s::Extent::not_applied, fault->cleanup, fault->directory_cleanup);
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    if (auto marker = lease.endpoint_migration_fence())
        return error("endpoint_migration", static_cast<int>(marker->code), marker->system,
                     s::Extent::not_applied, lease.close());
    const bool narrow = operation == EndpointDeclarationOp::inspect_binding ||
                        operation == EndpointDeclarationOp::bind;
    std::optional<FirstBinding> binding;
    std::optional<e::Row> row;
    if (narrow) {
        auto decoded = parse_binding(transfer::move(data));
        if (decoded)
            binding.emplace(*transfer::move(decoded));
    } else {
        auto decoded = e::parse_insert_declaration(transfer::move(data));
        if (decoded)
            row.emplace(*transfer::move(decoded));
    }
    if (!binding && !row)
        return error("input", 1, 0, s::Extent::not_applied, lease.close());
    config::Owner config_owner((directory / "config.toml").string());
    auto configuration = config_owner.dialogue();
    auto* cfg = std::get_if<config::DialogueConfig>(&configuration);
    if (!cfg) {
        auto failure = std::get<config::DialogueConfigFailure>(transfer::move(configuration));
        auto cleanup = lease.close();
        auto report = Json{{"status", "error"},
                           {"stage", "configuration"},
                           {"code", static_cast<int>(failure.code)},
                           {"source", static_cast<int>(failure.source)},
                           {"line", failure.line},
                           {"column", failure.column},
                           {"extent", static_cast<int>(s::Extent::not_applied)},
                           {"package_cleanup", cleanup.package},
                           {"root_cleanup", cleanup.root}}
                          .dump();
        stdio::line(stderr, {"pal-native llm: ", report.c_str()});
        return 2;
    }
    auto bundle = read_native_bundle();
    if (std::holds_alternative<BundleFailure>(bundle))
        return bundle_error("bundle", std::get<BundleFailure>(transfer::move(bundle)),
                            lease.close());
    auto deployment = std::get<BundleInventory>(transfer::move(bundle)).query;
    deployment.default_recovery_attempts = cfg->recovery_attempts;
    auto policy_error = [owner = &lease](model::ColdEndpointPolicyFault fault) {
        auto cleanup = owner->close();
        auto report = Json{{"status", "error"},
                           {"stage", "policy"},
                           {"policy_code", static_cast<int>(fault.code)},
                           {"field", static_cast<int>(fault.field)},
                           {"image_code", static_cast<int>(fault.image.code)},
                           {"image_system", fault.image.system.value()},
                           {"registry_close", static_cast<int>(fault.close.status.code)},
                           {"registry_joined", fault.close.joined},
                           {"extent", static_cast<int>(s::Extent::not_applied)},
                           {"package_cleanup", cleanup.package},
                           {"root_cleanup", cleanup.root}}
                          .dump();
        stdio::line(stderr, {"pal-native llm: ", report.c_str()});
        return 2;
    };
    if (operation != EndpointDeclarationOp::insert) {
        auto catalogue = e::inspect_persisted(database.string(), true);
        if (auto* fault = std::get_if<e::InventoryFault>(&catalogue))
            return error("catalogue", static_cast<int>(fault->code), fault->sqlite_code,
                         s::Extent::not_applied, lease.close());
        auto* rows = &std::get<e::PersistedInventory>(catalogue).rows;
        auto found = std::ranges::find(*rows, binding ? binding->endpoint : row->endpoint_id,
                                       &e::Row::endpoint_id);
        if (found == rows->end())
            return error("missing", 1, 0, s::Extent::not_applied, lease.close());
        if (binding) {
            auto bound = bind_existing(*found, *transfer::move(binding));
            if (!bound)
                return error("first_binding", 1, 0, s::Extent::not_applied, lease.close());
            row.emplace(*transfer::move(bound));
        }
        auto transition = model::inspect_cold_endpoint_transition(std::exchange(*found, {}),
                                                                  *transfer::move(row), deployment);
        if (std::holds_alternative<model::ColdEndpointPolicyFault>(transition))
            return policy_error(
                std::get<model::ColdEndpointPolicyFault>(transfer::move(transition)));
        auto plan = std::get<model::ColdEndpointTransition>(transfer::move(transition));
        auto observed = read_native_bundle();
        if (std::holds_alternative<BundleFailure>(observed))
            return bundle_error("bundle_changed", std::get<BundleFailure>(transfer::move(observed)),
                                lease.close());
        if (!same_bundle_images(transfer::move(deployment),
                                std::get<BundleInventory>(transfer::move(observed)).query))
            return error("bundle_changed", 1, 0, s::Extent::not_applied, lease.close());

        return EndpointReplacementOwner::finish(transfer::move(directory), transfer::move(database),
                                                transfer::move(lease), transfer::move(plan),
                                                operation == EndpointDeclarationOp::replace ||
                                                    operation == EndpointDeclarationOp::bind);
    }
    auto selection_id = row->endpoint_id;
    auto selection_enabled = row->enabled;
    auto candidate = model::inspect_cold_endpoint(*transfer::move(row), deployment);
    if (std::holds_alternative<model::ColdEndpointPolicyFault>(candidate))
        return policy_error(std::get<model::ColdEndpointPolicyFault>(transfer::move(candidate)));
    auto observed = read_native_bundle();
    if (std::holds_alternative<BundleFailure>(observed))
        return bundle_error("bundle_changed", std::get<BundleFailure>(transfer::move(observed)),
                            lease.close());
    auto fresh = std::get<BundleInventory>(transfer::move(observed));
    if (!same_bundle_images(transfer::move(deployment), transfer::move(fresh).query))
        return error("bundle_changed", 1, 0, s::Extent::not_applied, lease.close());
    std::optional<e::InitialSelectionAdmission> selection;
    std::optional<RoleLifecycleLease> role;
    if (initial_selection) {
        auto task_root = plugin_storage_root(directory, "bunshin");
        if (!task_root)
            return error("role_storage", 1, 0, s::Extent::not_applied, lease.close());
        if (!selection_enabled)
            return error("initial_selection_disabled", 1, 0, s::Extent::not_applied, lease.close());
        auto retained = read_endpoint_history(directory.string());
        if (!retained || retained.sequence != 0) {
            auto cleanup = lease.close();
            auto report = Json{{"status", "error"},
                               {"stage", "initial_selection_history"},
                               {"resident_sequence", retained.sequence},
                               {"history_code", static_cast<int>(retained.code)},
                               {"journal_code", static_cast<int>(retained.journal.code)},
                               {"system", retained.journal.system},
                               {"journal_cleanup", retained.journal.cleanup},
                               {"extent", static_cast<int>(s::Extent::not_applied)},
                               {"package_cleanup", cleanup.package},
                               {"root_cleanup", cleanup.root}}
                              .dump();
            stdio::line(stderr, {"pal-native llm: ", report.c_str()});
            return 2;
        }
        auto acquired = RoleLifecycleLease::acquire(*task_root, RoleLeaseUse::absence);
        if (auto* fault = std::get_if<RoleLeaseFailure>(&acquired)) {
            auto cleanup = lease.close();
            auto report = Json{{"status", "error"},
                               {"stage", "initial_selection_roles"},
                               {"code", static_cast<int>(fault->code)},
                               {"system", fault->system},
                               {"role_cleanup", fault->cleanup},
                               {"extent", static_cast<int>(s::Extent::not_applied)},
                               {"package_cleanup", cleanup.package},
                               {"root_cleanup", cleanup.root}}
                              .dump();
            stdio::line(stderr, {"pal-native llm: ", report.c_str()});
            return 2;
        }
        role.emplace(std::get<RoleLifecycleLease>(transfer::move(acquired)));
        auto admitted = EndpointInitialSelectionOwner::admit(
            transfer::move(selection_id), selection_enabled, transfer::move(retained));
        if (!admitted) {
            auto cleanup = role->close();
            return error("initial_selection", 1, cleanup, s::Extent::not_applied, lease.close());
        }
        selection.emplace(*transfer::move(admitted));
    }
    auto outcome = e::insert_persisted(
        database.string(), std::get<model::ColdEndpointAdmission>(transfer::move(candidate)),
        transfer::move(selection));
    auto role_cleanup = role ? role->close() : 0;
    auto cleanup = lease.close();
    if (auto* fault = std::get_if<e::InsertFault>(&outcome)) {
        static constexpr std::string_view stages[] = {"input",     "open",   "begin",
                                                      "catalogue", "exists", "endpoint",
                                                      "verify",    "commit", "selection"};
        auto output = Json{{"status", "error"},
                           {"stage", stages[static_cast<unsigned>(fault->stage)]},
                           {"storage_code", static_cast<int>(fault->storage.code)},
                           {"sqlite_code", fault->storage.sqlite_code},
                           {"cleanup_code", fault->storage.cleanup_code},
                           {"extent", static_cast<int>(fault->storage.extent)},
                           {"role_cleanup", role_cleanup},
                           {"package_cleanup", cleanup.package},
                           {"root_cleanup", cleanup.root}}
                          .dump();
        stdio::line(stderr, {"pal-native llm: ", output.c_str()});
        return 2;
    }
    auto receipt = std::get<e::InsertReceipt>(transfer::move(outcome));
    if (role_cleanup || !cleanup.ok())
        return error("lease_close", 1, role_cleanup, receipt.storage.extent, cleanup);
    std::string_view output =
        initial_selection
            ? "LLM endpoint declaration inserted and initially selected. Stored credentials were unchanged.\n"
              "Model declaration policy admitted; runtime access and binding are not verified by this operation.\n"
            : "LLM endpoint declaration inserted. Active selection and stored credentials were unchanged.\n"
              "Model declaration policy admitted; runtime access and binding are not verified by this operation.\n";
    if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
        std::fflush(stdout) == EOF)
        return error("output", 1, errno, receipt.storage.extent);
    return 0;
}
int add_endpoint(std::string root, std::string declaration, bool initial_selection) {
    return endpoint_declaration(transfer::move(root), transfer::move(declaration),
                                EndpointDeclarationOp::insert, initial_selection);
}
int check_endpoint_replacement(std::string root, std::string declaration, bool first_binding) {
    return endpoint_declaration(transfer::move(root), transfer::move(declaration),
                                first_binding ? EndpointDeclarationOp::inspect_binding
                                              : EndpointDeclarationOp::inspect_replacement,
                                false);
}
int replace_endpoint(std::string root, std::string declaration, bool first_binding) {
    return endpoint_declaration(
        transfer::move(root), transfer::move(declaration),
        first_binding ? EndpointDeclarationOp::bind : EndpointDeclarationOp::replace, false);
}

#endif
}
