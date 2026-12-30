#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "runtime_root_lease.hpp"
#include "../identity/service.hpp"
#include "../config/plugin_preferences.hpp"
#include "../config/plugin_roster.hpp"
#include "../channel/endpoint_configuration.hpp"
#include "../model/endpoint_inventory.hpp"
#include "pal_native/runtime_config.hpp"
#include <cstdio>
#include <ctime>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
namespace p = persistence;
namespace e = model::endpoints;
namespace s = model::settings;
using Json = ir::Json;
constexpr char stage_name[] = ".native-storage-initializing";
constexpr char database_name[] = "pal.sqlite3";
struct Result {
    std::string_view stage{};
    int system = 0, sqlite = 0, cleanup = 0;
    s::Extent extent = s::Extent::not_applied;
    [[nodiscard]] bool ok() const noexcept {
        return stage.empty();
    }
};
enum class Contents { root, packages, staging };
int only_entries(int directory, Contents expected) {
    int fd = ::pal::native_v1::posix::open_at(directory, ".",
                                              O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return errno;
    auto* entries = ::fdopendir(fd);
    if (!entries) {
        auto error = errno;
        ::close(fd);
        return error;
    }
    int result = 0;
    for (;;) {
        errno = 0;
        auto* item = ::readdir(entries);
        if (!item) {
            result = errno;
            break;
        }
        auto name = std::string_view(item->d_name);
        if (name == "." || name == ".." ||
            (expected == Contents::packages && name == ".runtime.lock") ||
            (expected == Contents::root && name == "packages") ||
            (expected == Contents::staging && name == database_name))
            continue;
        // Allow only optional, operator-authored config in a fresh root.
        if (expected == Contents::root && name == "config.toml") {
            struct stat info{};
            if (::fstatat(directory, item->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISREG(info.st_mode))
                continue;
        }
        result = EEXIST;
        break;
    }
    if (::closedir(entries) && !result)
        result = errno;
    return result;
}
bool same_entry(int parent, char const* name, int fd) {
    struct stat a{}, b{};
    return ::fstat(fd, &a) == 0 && ::fstatat(parent, name, &b, AT_SYMLINK_NOFOLLOW) == 0 &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
std::optional<std::string> timestamp() {
    auto now = std::time(nullptr);
    std::tm time{};
    char buffer[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &time) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time))
        return {};
    return std::string(buffer);
}
// Durable schema owned by the native storage initializer. The endpoint
// identity expression is the same one used by the native schema reader;
// these DDLs intentionally retain the legacy on-disk contract.
std::string schema() {
    return std::string(
               "CREATE TABLE llm_endpoints (endpoint_id TEXT PRIMARY KEY NOT NULL CHECK (") +
           std::string(e::inventory_detail::identity_check) + R"sql(),
    provider TEXT NOT NULL, model_id TEXT NOT NULL, display_name TEXT,
    wire_shape TEXT NOT NULL CHECK (wire_shape IN ('openai_completion','openai_response','anthropic_messages','gemini_interactions')),
    transport TEXT NOT NULL DEFAULT 'http' CHECK (transport IN ('http','websocket')),
    base_url TEXT NOT NULL, auth_kind TEXT NOT NULL DEFAULT 'api_key_ref' CHECK (auth_kind IN ('api_key_ref','oauth','local_provider_auth')),
    credential_ref TEXT NOT NULL, context_window INTEGER, max_output_tokens INTEGER, thinking_levels_blob JSON NOT NULL,
    default_thinking_level TEXT NOT NULL, supports_tools INTEGER NOT NULL DEFAULT 1, supports_streaming INTEGER NOT NULL DEFAULT 1,
    supports_vision INTEGER NOT NULL DEFAULT 0, input_modalities_blob JSON NOT NULL, output_modalities_blob JSON NOT NULL,
    priority INTEGER NOT NULL DEFAULT 0, enabled INTEGER NOT NULL DEFAULT 1, capabilities_blob JSON NOT NULL, notes TEXT,
    created_at TEXT NOT NULL, updated_at TEXT NOT NULL);
    CREATE UNIQUE INDEX llm_endpoints_provider_model_id ON llm_endpoints(provider,model_id);
    CREATE INDEX llm_endpoints_enabled_priority ON llm_endpoints(enabled,priority);
    CREATE INDEX llm_endpoints_enabled_supports_tools_supports_streaming ON llm_endpoints(enabled,supports_tools,supports_streaming);
    CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY NOT NULL,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);
    CREATE TABLE pal_personas(persona_id TEXT PRIMARY KEY NOT NULL,display_name TEXT NOT NULL,language TEXT NOT NULL,
      vibe TEXT,tone TEXT,core_policy JSON NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);
    CREATE TABLE user_preferences(preference_id TEXT PRIMARY KEY NOT NULL,style_preference TEXT,timezone TEXT,preferences_blob JSON NOT NULL,
      created_at TEXT NOT NULL,updated_at TEXT NOT NULL);
    )sql" + config::plugins::bundle_schema +
           channel::configuration::schema;
}
Result prepare(std::string path, std::string stamp) {
    {
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX,
                                    nullptr);
        sqlite::Database db(raw);
        if (code != SQLITE_OK)
            return {"schema_open", 0, code};
        auto ddl = schema();
        if (code = sqlite3_exec(raw, "PRAGMA foreign_keys=ON; BEGIN IMMEDIATE;", nullptr, nullptr,
                                nullptr);
            code != SQLITE_OK)
            return {"schema_begin", 0, code};
        if (code = sqlite3_exec(raw, ddl.c_str(), nullptr, nullptr, nullptr); code != SQLITE_OK) {
            auto error = s::rollback_transaction(
                &db, s::detail::sqlite_failure(sqlite3_extended_errcode(raw)), false);
            return {"schema", 0, error.sqlite_code, error.cleanup_code};
        }
        auto commit = s::commit_transaction(&db);
        if (!commit)
            return {"schema_commit", 0, commit.sqlite_code, commit.cleanup_code};
        auto* closing = db.release();
        if (code = sqlite3_close(closing); code != SQLITE_OK) {
            sqlite3_close_v2(closing);
            return {"schema_close", 0, code};
        }
    }
    {
        // Use the existing identity service, not a new copy of persona defaults.
        identity::ResidentIdentityOwner owner;
        auto configured = owner.configure(path);
        if (!configured)
            return {"identity_open", 0, configured.sqlite_code, configured.cleanup_code};
        auto actual = owner.apply(identity::EnsureDefaults{transfer::move(stamp)});
        if (!actual.storage || !actual.snapshot.persona || !actual.snapshot.preferences)
            return {"identity_defaults", 0, actual.storage.sqlite_code,
                    actual.storage.cleanup_code};
    }
    auto inventory = e::inspect_persisted(path, true);
    auto* checked = std::get_if<e::PersistedInventory>(&inventory);
    if (!checked || checked->active || !checked->rows.empty())
        return {"verify"};
    auto plugins = config::plugins::read(path);
    if (auto* fault = std::get_if<config::plugins::Fault>(&plugins))
        return {"plugin_configuration", 0, fault->sqlite_code};
    auto roster = std::get<config::plugins::Snapshot>(transfer::move(plugins));
    if (!roster.bundle_table_present || !roster.preferences.empty() || !roster.bundles.empty())
        return {"plugin_configuration"};
    auto channels = channel::configuration::inspect(path);
    if (auto* fault = std::get_if<channel::configuration::Fault>(&channels))
        return {"channel_configuration", 0, fault->sqlite_code};
    if (!std::get<channel::configuration::Inventory>(channels).empty())
        return {"channel_configuration"};
    return {};
}

Result initialize(std::string root, p::Descriptor directory) {
    struct stat info{};
    if (!directory.valid() || ::fstat(directory.get(), &info) || info.st_uid != geteuid() ||
        (info.st_mode & 0077))
        return {"private_root", EACCES};
    if (auto code = only_entries(directory.get(), Contents::root))
        return {"not_pristine", code};
    p::Descriptor packages(::pal::native_v1::posix::open_at(
        directory.get(), "packages", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!packages.valid())
        return {"packages", errno};
    if (auto code = only_entries(packages.get(), Contents::packages))
        return {"not_pristine", code};
    if (auto code = packages.close())
        return {"packages_close", code};
    config::Owner owner(root + "/config.toml");
    if (!std::holds_alternative<config::DialogueConfig>(owner.dialogue()))
        return {"configuration"};
    auto stamp = timestamp();
    if (!stamp)
        return {"timestamp"};
    if (::mkdirat(directory.get(), stage_name, 0700))
        return {"stage_create", errno};
    // Only remove entries held by this attempt. An unmatched staging entry refuses retry.
    struct Staging {
        p::Descriptor directory, stage, file;
        Result finish(Result result) {
            if (file.valid()) {
                if (same_entry(stage.get(), database_name, file.get())) {
                    if (::unlinkat(stage.get(), database_name, 0) && !result.cleanup)
                        result.cleanup = errno;
                } else if (!result.cleanup)
                    result.cleanup = ESTALE;
                if (auto code = file.close(); !result.cleanup)
                    result.cleanup = code;
            }
            if (stage.valid() && same_entry(directory.get(), stage_name, stage.get())) {
                if (::unlinkat(directory.get(), stage_name, AT_REMOVEDIR) && !result.cleanup)
                    result.cleanup = errno;
            } else if (!result.cleanup)
                result.cleanup = ESTALE;
            if (auto code = stage.close(); !result.cleanup)
                result.cleanup = code;
            if (::fsync(directory.get()) && !result.cleanup)
                result.cleanup = errno;
            if (auto code = directory.close(); !result.cleanup)
                result.cleanup = code;
            if (result.ok() && result.cleanup)
                return {"cleanup", result.system, result.sqlite, result.cleanup, result.extent};
            return result;
        }
    };
    p::Descriptor stage(::pal::native_v1::posix::open_at(
        directory.get(), stage_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    Staging pending{transfer::move(directory), transfer::move(stage), {}};
    if (!pending.stage.valid())
        return pending.finish({"stage_open", errno});
    pending.file.reset(p::Descriptor(::pal::native_v1::posix::open_at(
        pending.stage.get(), database_name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
        0600)));
    if (!pending.file.valid())
        return pending.finish({"database_create", errno});
    auto path = root + "/" + stage_name + "/" + database_name;
    auto result = prepare(transfer::move(path), *transfer::move(stamp));
    if (!result.ok())
        return pending.finish(result);
    if (auto code = only_entries(pending.stage.get(), Contents::staging))
        return pending.finish({"unsettled_database", code});
    // The SQLite handles have all closed. Publish exactly the prepared
    // private file, never overwrite, and settle the directory entry.
    p::Descriptor named_root(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    struct stat named{}, held{};
    if (!named_root.valid() || ::fstat(named_root.get(), &named) ||
        ::fstat(pending.directory.get(), &held) || named.st_dev != held.st_dev ||
        named.st_ino != held.st_ino ||
        !same_entry(pending.directory.get(), stage_name, pending.stage.get()) ||
        !same_entry(pending.stage.get(), database_name, pending.file.get()))
        return pending.finish({"stage_replaced", ESTALE});
    if (auto code = named_root.close())
        return pending.finish({"root_close", code});
    if (::fsync(pending.file.get()))
        return pending.finish({"database_sync", errno});
    if (::linkat(pending.stage.get(), database_name, pending.directory.get(), database_name, 0))
        return pending.finish({"publish", errno});
    if (::fsync(pending.directory.get()))
        return pending.finish({"publish_sync", errno, 0, 0, s::Extent::unknown});
    return pending.finish({{}, 0, 0, 0, s::Extent::committed});
}
int report(Result outcome, RuntimeLeaseCleanup cleanup, int lease_code, int directory_cleanup) {
    auto encoded = Json{{"stage", outcome.stage},
                        {"system", outcome.system},
                        {"sqlite", outcome.sqlite},
                        {"cleanup", outcome.cleanup},
                        {"extent", static_cast<int>(outcome.extent)},
                        {"package_cleanup", cleanup.package},
                        {"root_cleanup", cleanup.root},
                        {"lease_code", lease_code},
                        {"directory_cleanup", directory_cleanup}}
                       .dump();
    stdio::line(stderr, {"pal-native init-storage: ", encoded.c_str()});
    return 2;
}
}
int initialize_storage(std::string path) {
    std::error_code ec;
    auto root = std::filesystem::canonical(transfer::move(path), ec).string();
    if (ec || !std::filesystem::is_directory(root, ec) || ec)
        return report({"root", ec.value()}, {}, 0, 0);
    // Avoid even creating the lease file in a non-private runtime root.
    {
        p::Descriptor directory(::pal::native_v1::posix::open_file(
            root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        struct stat info{};
        if (!directory.valid() || ::fstat(directory.get(), &info) || info.st_uid != geteuid() ||
            (info.st_mode & 0077))
            return report({"private_root", EACCES}, {}, 0, 0);
        if (auto code = directory.close())
            return report({"root_close", code}, {}, 0, 0);
    }
    auto acquired = RuntimeRootLease::acquire(root);
    if (auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
        return report({"root_lock", fault->system}, fault->cleanup, static_cast<int>(fault->code),
                      fault->directory_cleanup);
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    auto marker = lease.endpoint_migration_fence();
    auto outcome = marker ? Result{"endpoint_migration", marker->system}
                          : initialize(transfer::move(root), lease.directory());
    auto cleanup = lease.close();
    if (!cleanup.ok() && outcome.ok())
        return report(
            {"lease_close", outcome.system, outcome.sqlite, outcome.cleanup, outcome.extent},
            cleanup, 0, 0);
    if (!outcome.ok())
        return report(outcome, cleanup, 0, 0);
    constexpr std::string_view message =
        "Native storage initialized. No endpoint or credential was selected or provisioned.\n";
    if (std::fwrite(message.data(), 1, message.size(), stdout) != message.size() ||
        std::fflush(stdout) == EOF) {
        std::fputs("pal-native init-storage: output failed after committed initialization\n",
                   stderr);
        return 2;
    }
    return 0;
}
int inspect_plugin_configuration(std::string root) {
    auto outcome = config::plugins::read(
        (std::filesystem::path(transfer::move(root)) / database_name).string());
    if (auto* fault = std::get_if<config::plugins::Fault>(&outcome)) {
        auto encoded = Json{{"status", "error"},
                            {"stage", static_cast<int>(fault->stage)},
                            {"sqlite", fault->sqlite_code}}
                           .dump();
        stdio::line(stderr, {"pal-native plugin configuration: ", encoded.c_str()});
        return 2;
    }
    auto snapshot = std::get<config::plugins::Snapshot>(transfer::move(outcome));
    Json preferences = Json::array(), bundles = Json::array();
    for (auto row = snapshot.preferences.begin(); row != snapshot.preferences.end(); ++row)
        preferences.push_back({{"id", std::exchange(row->id, {})},
                               {"enabled", row->enabled ? Json(*row->enabled) : Json(nullptr)}});
    for (auto row = snapshot.bundles.begin(); row != snapshot.bundles.end(); ++row)
        bundles.push_back({{"id", std::exchange(row->id, {})},
                           {"version", std::exchange(row->version, {})},
                           {"enabled", row->enabled}});
    auto encoded = Json{{"status", "observed"},
                        {"bundle_table_present", snapshot.bundle_table_present},
                        {"preferences", transfer::move(preferences)},
                        {"bundles", transfer::move(bundles)}}
                       .dump();
    encoded += '\n';
    return std::fwrite(encoded.data(), 1, encoded.size(), stdout) == encoded.size() &&
                   std::fflush(stdout) == 0
               ? 0
               : 2;
}

int inspect_plugin_roster(std::string root) {
    namespace plugins = config::plugins;
    auto refusal = [](std::string_view stage, int system) {
        auto diagnostic = Json{{"status", "error"}, {"stage", stage}, {"system", system}}.dump();
        stdio::line(stderr, {"pal-native plugin roster: ", diagnostic.c_str()});
        return 2;
    };
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec) || ec)
        return refusal("root", ec.value());
    auto database = directory / database_name;
    if (!std::filesystem::is_regular_file(database, ec) || ec)
        return refusal("database", ec.value());
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* failure = std::get_if<RuntimeLeaseFailure>(&acquired)) {
        auto diagnostic = Json{
            {"status", "error"},
            {"stage", "root_lock"},
            {"code", static_cast<int>(failure->code)},
            {"system",
             failure->system}}.dump();
        stdio::line(stderr, {"pal-native plugin roster: ", diagnostic.c_str()});
        return 2;
    }
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    auto read = plugins::read(database.string(), true);
    if (auto* fault = std::get_if<plugins::Fault>(&read)) {
        auto cleanup = lease.close();
        auto diagnostic = Json{
            {"status", "error"},
            {"stage", "preferences"},
            {"code", static_cast<int>(fault->stage)},
            {"sqlite", fault->sqlite_code},
            {"package_cleanup", cleanup.package},
            {"root_cleanup",
             cleanup.root}}.dump();
        stdio::line(stderr, {"pal-native plugin roster: ", diagnostic.c_str()});
        return 2;
    }
    auto outcome = plugins::observe_roster(transfer::move(directory),
                                           std::get<plugins::Snapshot>(transfer::move(read)));
    auto cleanup = lease.close();
    if (auto* fault = std::get_if<plugins::RosterFault>(&outcome)) {
        auto diagnostic = Json{
            {"status", "error"},
            {"stage", "manifest"},
            {"code", static_cast<int>(fault->stage)},
            {"source", static_cast<int>(fault->source)},
            {"identity", std::exchange(fault->identity, {})},
            {"system", fault->system},
            {"line", fault->line},
            {"column", fault->column},
            {"package_cleanup", cleanup.package},
            {"root_cleanup",
             cleanup.root}}.dump();
        stdio::line(stderr, {"pal-native plugin roster: ", diagnostic.c_str()});
        return 2;
    }
    if (!cleanup.ok()) {
        std::fputs("pal-native plugin roster: lease close refused\n", stderr);
        return 2;
    }
    auto roster = std::get<plugins::Roster>(transfer::move(outcome));
    Json rows = Json::array(), missing = Json::array();
    for (auto row = roster.rows.begin(); row != roster.rows.end(); ++row) {
        auto* facts = &row->manifest;
        rows.push_back({{"id", std::exchange(facts->id, {})},
                        {"module", std::exchange(facts->module, {})},
                        {"version", std::exchange(facts->version, {})},
                        {"source", facts->source == plugins::Source::first_party ? "first_party"
                                                                                 : "third_party"},
                        {"enabled", row->enabled},
                        {"enabled_source", static_cast<int>(row->enabled_source)},
                        {"removal_pending", row->removal_pending},
                        {"requires_plugins", std::exchange(facts->requires_plugins, {})},
                        {"requires_ports", std::exchange(facts->requires_ports, {})},
                        {"channel_types", std::exchange(facts->channel_types, {})}});
    }
    for (auto item = roster.missing.begin(); item != roster.missing.end(); ++item)
        missing.push_back({{"plugin", std::exchange(item->plugin, {})},
                           {"dependency", std::exchange(item->dependency, {})}});
    auto encoded =
        Json{{"status", "observed"},
             {"rows", transfer::move(rows)},
             {"dependency_order", std::exchange(roster.dependency_order, {})},
             {"missing", transfer::move(missing)},
             {"persisted_without_manifest", transfer::move(roster).persisted_without_manifest}}
            .dump();
    encoded += '\n';
    return std::fwrite(encoded.data(), 1, encoded.size(), stdout) == encoded.size() &&
                   std::fflush(stdout) == 0
               ? 0
               : 2;
}

}
