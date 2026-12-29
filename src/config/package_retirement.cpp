#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/drain.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_retirement.hpp"
#include "package_storage.hpp"
#include "plugin_data.hpp"
#include "pal_native/json_values.hpp"
#include "../security/archive_redaction.hpp"
#include <toml++/toml.hpp>
#include <dirent.h>
#include <chrono>
#include <filesystem>
#include <ctime>
#include <set>
namespace pal::native_v1::config::packages::removal {
namespace {
using ir::Json;
using persistence::Descriptor;
namespace pd = plugin_data;
using Directory = std::variant<Descriptor, Failure>;
constexpr int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY;
Directory directory(int base, std::string path, bool create) {
    if (!artifact::safe_path(path))
        return Failure{"Invalid directory", EINVAL};
    Descriptor current;
    for (;;) {
        auto split = path.find('/');
        auto child = persistence::open_child(base, path.substr(0, split).c_str(), create);
        if (!child.failure.ok())
            return Failure{"Unsafe or inaccessible package directory", child.failure.system};
        current.reset(transfer::move(child).value);
        if (!current.valid() || split == path.npos)
            return current;
        base = current.get();
        path.erase(0, split + 1);
    }
}
Directory directory(int base, std::string path) {
    return directory(base, transfer::move(path), false);
}

using Names = std::variant<std::vector<std::string>, Failure>;
Names entries(int fd) {
    std::vector<std::string> names;
    if (fd < 0)
        return names;
    int copy = ::pal::native_v1::posix::open_at(fd, ".", flags);
    if (copy < 0)
        return Failure{"Package listing unavailable", errno};
    auto* stream = ::fdopendir(copy);
    if (!stream) {
        int code = errno;
        ::close(copy);
        return Failure{"Package listing unavailable", code};
    }
    int code = 0;
    for (;;) {
        errno = 0;
        auto* item = ::readdir(stream);
        if (!item) {
            code = errno;
            break;
        }
        std::string name = item->d_name;
        if (name == "." || name == "..")
            continue;
        if (names.size() >= 16384) {
            code = EFBIG;
            break;
        }
        names.push_back(transfer::move(name));
    }
    if (::closedir(stream) && !code)
        code = errno;
    if (code)
        return Failure{"Package ownership listing failed", code};
    return names;
}
Outcome manifest(int fd, std::string expected) {
    if (fd < 0)
        return Json(nullptr);
    Descriptor file(::pal::native_v1::posix::open_at(
        fd, "plugin.toml", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid()) {
        if (errno == ENOENT)
            return Json(nullptr);
        return Failure{"Plugin manifest unavailable", errno};
    }
    struct stat st{};
    if (::fstat(file.get(), &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > 1024 * 1024)
        return Failure{"Invalid plugin manifest file", EINVAL};
    std::string text(static_cast<size_t>(st.st_size), '\0');
    size_t offset = 0;
    while (offset < text.size()) {
        auto n = ::read(file.get(), text.data() + offset, text.size() - offset);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return Failure{"Plugin manifest read failed", n < 0 ? errno : EIO};
        offset += static_cast<size_t>(n);
    }
    auto doc = toml::parse(std::string_view(text));
    if (!doc)
        return Failure{"Invalid plugin manifest", EINVAL};
    auto* table = &doc.table();
    if (!expected.empty() && (*table)["plugin_id"].value<std::string>() != expected)
        return Failure{"Plugin installation identity does not match directory", EINVAL};
    if (!table->contains("uninstall"))
        return Json(nullptr);
    if (!(*table)["uninstall"].is_table())
        return Failure{"Invalid uninstall declaration", EINVAL};
    auto data = (*table)["uninstall"]["data_paths"];
    if (!data)
        return Json(nullptr);
    if (!data.is_array())
        return Failure{"Invalid uninstall data paths", EINVAL};
    Json list = Json::array();
    auto* arr = data.as_array();
    for (auto node = arr->begin(); node != arr->end(); ++node) {
        auto path = node->value<std::string>();
        if (!path)
            return Failure{"Invalid uninstall data path", EINVAL};
        list.push_back(*transfer::move(path));
    }
    return list;
}
std::string ownership_key(std::string path) {
    for (auto ch = path.begin(); ch != path.end(); ++ch)
        if (*ch >= 'A' && *ch <= 'Z')
            *ch += 'a' - 'A';
    return path;
}
Error check_path(int base, std::string path) {
    static constexpr std::string_view protected_names[]{
        "core", "channel", "security", "bunshin", "bunshin-role", "mcp", "lsp", "web_fetch"};
    if (!artifact::safe_path(path) || !path.starts_with("data/") ||
        path.find_first_of("*?[]") != path.npos ||
        std::ranges::find(protected_names, ownership_key(path.substr(5, path.find('/', 5) - 5))) !=
            std::end(protected_names))
        return Failure{"Unsafe plugin data path", EINVAL};
    auto dir = directory(base, path.substr(0, path.rfind('/')));
    if (std::holds_alternative<Failure>(dir))
        return std::get<Failure>(transfer::move(dir));
    auto parent = std::get<Descriptor>(transfer::move(dir));
    if (!parent.valid())
        return {};
    struct stat st{};
    if (::fstatat(parent.get(), path.substr(path.rfind('/') + 1).c_str(), &st,
                  AT_SYMLINK_NOFOLLOW)) {
        if (errno != ENOENT)
            return Failure{"Plugin data path stat failed", errno};
    } else if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
        return Failure{"Plugin data path traverses a symlink or special file", EINVAL};
    return {};
}
bool contains_path(std::string_view parent, std::string_view child) {
    return parent == child || (child.starts_with(parent) && child.size() > parent.size() &&
                               child[parent.size()] == '/');
}
std::string now() {
    auto value = std::time(nullptr);
    std::tm utc{};
    char text[40]{};
    if (value == std::time_t(-1) || !gmtime_r(&value, &utc) ||
        !std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S+00:00", &utc))
        return {};
    return text;
}
Failure cancelled() {
    return {"Plugin removal cancelled", ECANCELED};
}
Error update_preference(pd::Owner* db, std::string key, std::optional<std::string> value) {
    auto result = value ? db->apply(pd::PreferenceSet{key, now(), *value})
                        : db->apply(pd::PreferenceDelete{key});
    if (!result.status.ok())
        return Failure{"Retained plugin preference write failed", result.status.system};
    auto check = db->apply(pd::PreferenceGet{key});
    if (!check.status.ok() || check.preference != value)
        return Failure{"Retained plugin preference unconfirmed", check.status.system};
    return {};
}
}
Error Transaction::validate_ownership() {
    auto* declared = &record["data_paths"];
    if (!declared->is_array())
        return Failure{
            "Plugin has no [uninstall] data_paths declaration; use ordinary uninstall or add a complete ownership declaration",
            EINVAL};
    std::set<std::string> paths;
    Json normalized = Json::array();
    for (auto item = declared->begin(); item != declared->end(); ++item) {
        if (!item->is_string())
            return Failure{"Invalid plugin data path", EINVAL};
        auto path = item->get<std::string>();
        if (auto error = check_path(base.get(), path))
            return error;
        if (paths.insert(path).second)
            normalized.push_back(transfer::move(path));
    }
    wire_json::replace(declared, transfer::move(normalized));
    auto conflict = [owned = &paths](Json other) -> Error {
        if (other.is_null())
            return {};
        if (!other.is_array())
            return Failure{"Invalid retained ownership", EINVAL};
        for (auto entry = other.begin(); entry != other.end(); ++entry) {
            if (!entry->is_string())
                return Failure{"Invalid retained data path", EINVAL};
            auto path = entry->get<std::string>();
            if (!artifact::safe_path(path))
                return Failure{"Unsafe retained data path", EINVAL};
            for (auto mine = owned->begin(); mine != owned->end(); ++mine)
                if (contains_path(ownership_key(*mine), ownership_key(path)) ||
                    contains_path(ownership_key(path), ownership_key(*mine)))
                    return Failure{"Plugin data ownership overlaps another plugin", EINVAL};
        }
        return {};
    };
    auto scan = [this, conflict](int folder, bool community_root) -> Error {
        auto names = entries(folder);
        if (std::holds_alternative<Failure>(names))
            return std::get<Failure>(transfer::move(names));
        for (auto name :
             transfer::Drain{std::get<std::vector<std::string>>(transfer::move(names))}) {
            if (community_root && name == id)
                continue;
            struct stat st{};
            if (::fstatat(folder, name.c_str(), &st, AT_SYMLINK_NOFOLLOW))
                return Failure{"Plugin ownership lookup failed", errno};
            if (S_ISLNK(st.st_mode))
                return Failure{"Plugin ownership directory is a symlink", EINVAL};
            if (!S_ISDIR(st.st_mode))
                continue;
            Descriptor child(::pal::native_v1::posix::open_at(folder, name.c_str(), flags));
            if (!child.valid())
                return Failure{"Plugin directory unavailable", errno};
            auto result = manifest(child.get(), {});
            if (std::holds_alternative<Failure>(result))
                return std::get<Failure>(transfer::move(result));
            if (auto error = conflict(std::get<Json>(transfer::move(result))))
                return Failure{error->diagnostic, error->system};
        }
        return {};
    };
    if (auto error = scan(community.get(), true))
        return Failure{error->diagnostic, error->system};
    auto builtins = directory(base.get(), "plugins/_builtin");
    if (std::holds_alternative<Failure>(builtins))
        return std::get<Failure>(transfer::move(builtins));
    if (auto error = scan(std::get<Descriptor>(builtins).get(), false))
        return Failure{error->diagnostic, error->system};
    Descriptor distribution(
        ::pal::native_v1::posix::open_file((source + "/pal/plugins_builtin").c_str(), flags));
    if (!distribution.valid())
        return Failure{"Builtin ownership unavailable", errno};
    if (auto error = scan(distribution.get(), false))
        return Failure{error->diagnostic, error->system};
    auto names = entries(fence.records.get());
    if (std::holds_alternative<Failure>(names))
        return std::get<Failure>(transfer::move(names));
    auto env = root + "/packages/environments/plugin/" + id;
    record.erase("retained_environment");
    for (auto name : transfer::Drain{std::get<std::vector<std::string>>(transfer::move(names))}) {
        if (!name.ends_with(".json") || name == "plugin-" + id + ".json")
            continue;
        auto result = storage::read(fence.records.get(), name);
        if (std::holds_alternative<Failure>(result))
            return std::get<Failure>(transfer::move(result));
        auto* item = &std::get<Json>(result);
        if (name.starts_with("plugin-") && (*item)["data_purged"] != true)
            if (auto error = conflict((*item)["data_paths"]))
                return Failure{error->diagnostic, error->system};
        if ((*item)["environment"].is_null())
            continue;
        if (!(*item)["environment"].is_string())
            return Failure{"Invalid package environment path", EINVAL};
        auto path = (*item)["environment"].get<std::string>();
        std::error_code ec;
        auto resolved = std::filesystem::weakly_canonical(path, ec);
        if (ec || path.find('\0') != path.npos)
            return Failure{"Package environment lookup failed", ec.value()};
        if (contains_path(env, resolved.string()) ||
            contains_path(env, std::filesystem::path(path).lexically_normal().string()))
            wire_json::put(&record, "retained_environment", env);
    }
    return {};
}
Opened open(std::string root, std::string source, job::Launch launch, std::stop_token stop) {
    auto* op = std::get_if<job::Uninstall>(&launch.operation);
    if (!op || !job_id(launch.id) || !package_id(op->name) || root.empty() || root.front() != '/' ||
        source.empty() || source.front() != '/')
        return Failure{"Invalid plugin removal request", EINVAL};
    auto admission = publication::acquire(root, stop);
    if (std::holds_alternative<Failure>(admission))
        return std::get<Failure>(transfer::move(admission));
    if (std::holds_alternative<InstallBusy>(admission))
        return InstallBusy{};
    Transaction tx{.fence = std::get<publication::Fence>(transfer::move(admission)),
                   .root = root,
                   .source = source,
                   .id = op->name,
                   .job = launch.id};
    auto id = tx.id;
    tx.base.reset(Descriptor(::pal::native_v1::posix::open_file(root.c_str(), flags)));
    if (!tx.base.valid())
        return Failure{"Runtime root unavailable", errno};
    auto builtin = directory(tx.base.get(), "plugins/_builtin/" + id);
    if (std::holds_alternative<Failure>(builtin))
        return std::get<Failure>(transfer::move(builtin));
    struct stat st{};
    if (std::get<Descriptor>(builtin).valid() ||
        !::lstat((source + "/pal/plugins_builtin/" + id + "/plugin.toml").c_str(), &st))
        return Failure{
            "Built-in plugins cannot be uninstalled; use manage_plugin operation=disable", EINVAL};
    if (errno != ENOENT)
        return Failure{"Builtin identity unavailable", errno};
    auto community = directory(tx.base.get(), "plugins/community");
    if (std::holds_alternative<Failure>(community))
        return std::get<Failure>(transfer::move(community));
    tx.community.reset(std::get<Descriptor>(transfer::move(community)));
    if (tx.community.valid()) {
        auto target = directory(tx.community.get(), id);
        if (std::holds_alternative<Failure>(target))
            return std::get<Failure>(transfer::move(target));
        tx.installed.reset(std::get<Descriptor>(transfer::move(target)));
    }
    if (!tx.installed.valid()) {
        auto channel = directory(tx.base.get(), "channel/providers/" + id);
        if (std::holds_alternative<Failure>(channel))
            return std::get<Failure>(transfer::move(channel));
        if (std::get<Descriptor>(channel).valid())
            return Failure{
                "Provider uninstall is not supported; only community plugins can be uninstalled",
                EINVAL};
    }
    auto prior = storage::read(tx.fence.records.get(), "plugin-" + id + ".json");
    if (auto* error = std::get_if<Failure>(&prior)) {
        if (error->system != ENOENT)
            return std::get<Failure>(transfer::move(prior));
    } else
        wire_json::replace(&tx.previous, std::get<Json>(transfer::move(prior)));
    auto data = manifest(tx.installed.get(), id);
    if (std::holds_alternative<Failure>(data))
        return std::get<Failure>(transfer::move(data));

    wire_json::replace(&tx.record, tx.previous.is_object() ? tx.previous : Json::object());
    if ((tx.record.contains("id") && tx.record["id"] != id) ||
        (tx.record.contains("kind") && tx.record["kind"] != "plugin"))
        return Failure{"Plugin record identity differs", EINVAL};
    bool pending = tx.record["status"] == "uninstalled" ||
                   tx.record["status"] == "cleanup_failed" || tx.record["status"] == "uninstalling";
    if (pending) {
        if (tx.record["id"] != id || tx.record["kind"] != "plugin" ||
            tx.record["operation"] != "uninstall" || !tx.record["purge_data"].is_boolean() ||
            !tx.record["stage"].is_string() || !tx.record.contains("data_paths") ||
            (tx.record.contains("data_purged") && !tx.record["data_purged"].is_boolean()))
            return Failure{"Invalid uninstall recovery record", EINVAL};
        if (tx.installed.valid() && (tx.record["status"] == "uninstalled" ||
                                     tx.record["data_paths"] != std::get<Json>(data)))
            return Failure{"Plugin installation changed during removal", ESTALE};
    } else
        wire_json::put(&tx.record, "data_paths", std::get<Json>(transfer::move(data)));
    bool purge = op->purge_data || (pending && tx.record["purge_data"] == true &&
                                    !tx.record.value("data_purged", false));
    if (purge)
        if (auto failure = tx.validate_ownership())
            return *transfer::move(failure);
    pd::Owner db;
    if (auto status = db.configure_preferences(root + "/pal.sqlite3"); !status.ok())
        return Failure{"Plugin preferences unavailable", status.system};
    auto row = db.installation(id, root + "/plugins/community/" + id);
    if (!row.status.ok())
        return Failure{"Plugin registration unavailable or outside community directory",
                       row.status.system};
    if (!tx.installed.valid() && row.rows.empty() && !pending)
        return Json{{"id", id}, {"status", "uninstalled"}, {"already_uninstalled", true}};
    if (!pending) {
        auto token = persistence::random_hash();
        if (!token.failure.ok())
            return Failure{"Uninstall operation identity unavailable", EIO};
        wire_json::put(&tx.record, "operation_id", persistence::hex(token.value).substr(0, 32));
    }
    if (!tx.record["operation_id"].is_string() ||
        !job_id(tx.record["operation_id"].get<std::string>()))
        return Failure{"Invalid uninstall operation identity", EINVAL};
    tx.retired.assign("uninstall-" + tx.record["operation_id"].get<std::string>());
    auto path = root + "/packages/previous/plugin/" + id + "/" + tx.retired;
    if (pending && tx.record["retired_path"] != path)
        return Failure{"Invalid uninstall retirement path", EINVAL};
    if (tx.record["status"] == "uninstalled" &&
        (!purge || (tx.record.contains("data_purged") && tx.record["data_purged"] == true)))
        return std::exchange(tx.previous, {});
    auto archive = directory(tx.base.get(), "packages/previous/plugin/" + id, true);
    if (std::holds_alternative<Failure>(archive))
        return std::get<Failure>(transfer::move(archive));
    tx.archive.reset(std::get<Descriptor>(transfer::move(archive)));
    auto retired = directory(tx.archive.get(), tx.retired);
    if (std::holds_alternative<Failure>(retired))
        return std::get<Failure>(transfer::move(retired));
    if (tx.installed.valid() && std::get<Descriptor>(retired).valid())
        return Failure{"Both installed and retired directories exist; refusing to overwrite either",
                       EEXIST};
    wire_json::put(&tx.record, "id", id);
    wire_json::put(&tx.record, "kind", "plugin");
    wire_json::put(&tx.record, "operation", "uninstall");
    wire_json::put(&tx.record, "purge_data", purge);
    wire_json::put(&tx.record, "retired_path", transfer::move(path));
    wire_json::put(&tx.record, "status", "uninstalling");
    return tx;
}
Error Transaction::save(std::string stage) {
    wire_json::put(&record, "stage", transfer::move(stage));
    wire_json::put(
        &record, "updated_at",
        std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count());
    if (ir::validate_wire_json(&record))
        return Failure{"Invalid removal record", EINVAL};
    auto result =
        storage::publish(fence.records.get(), "plugin-" + id + ".json", record.dump(), false);
    intent_visible = intent_visible || !result || result->visible;
    if (result)
        return (*transfer::move(result)).failure;
    return {};
}
Error Transaction::purge(std::stop_token stop) {
    if (auto failure = save("purging"))
        return failure;
    if (auto failure = validate_ownership())
        return failure;
    auto paths = record["data_paths"].get<std::vector<std::string>>();
    paths.push_back("packages/previous/plugin/" + id);
    if (!record.contains("retained_environment"))
        paths.push_back("packages/environments/plugin/" + id);
    for (auto path = paths.begin(); path != paths.end(); ++path) {
        if (stop.stop_requested())
            return cancelled();
        wire_json::put(&record, "pending_cleanup", root + "/" + *path);
        if (auto failure = save("purging"))
            return failure;
        if (auto failure = cleanup(*path))
            return failure;
    }
    pd::Owner db;
    if (auto status = db.configure_preferences(root + "/pal.sqlite3"); !status.ok())
        return Failure{"Plugin preference deletion unavailable", status.system};
    if (auto failure = update_preference(&db, "plugin.retained:" + id, {}))
        return Failure{failure->diagnostic, failure->system};
    wire_json::put(&record, "data_purged", true);
    return {};
}
Receipt Transaction::perform(Ticket ticket, std::optional<Failure> cause, std::stop_token stop) {
    if (ticket.job != job)
        return {ticket, Failure{"Stale removal job", ESTALE}};
    auto effect = ticket.effect;
    auto apply = [this, effect, stop](std::optional<Failure> cause) -> Error {
        if (effect == Effect::Recover) {
            wire_json::put(&record, "status", "cleanup_failed");
            if (!cause)
                return Failure{"Missing cleanup failure", EPROTO};
            auto masked = security::redact_archive_text(std::exchange(cause->diagnostic, {}));
            auto* text = std::get_if<std::string>(&masked);
            wire_json::put(&record, "error",
                           text && !text->empty() && ir::valid_utf8(*text)
                               ? *text
                               : "Cleanup diagnostic unavailable");
            return save(record.value("stage", "detaching"));
        }
        auto key = "plugin.retained:" + id;
        if (effect == Effect::Undo) {
            Error error;
            if (changed_preference) {
                pd::Owner db;
                if (auto status = db.configure_preferences(root + "/pal.sqlite3"); !status.ok())
                    error.emplace(Failure{"Plugin preference recovery unavailable", status.system});
                else if (auto fault = update_preference(&db, key, retained))
                    error.emplace(Failure{fault->diagnostic, fault->system});
            }
            if (intent_visible) {
                auto filename = "plugin-" + id + ".json";
                if (previous.is_object()) {
                    if (auto failed =
                            storage::publish(fence.records.get(), filename, previous.dump(), false))
                        return Failure{"Plugin intent rollback failed" +
                                           (error ? "; " + error->diagnostic : ""),
                                       failed->failure.system};
                } else if (::unlinkat(fence.records.get(), filename.c_str(), 0) ||
                           ::fsync(fence.records.get()))
                    return Failure{"Plugin intent removal failed" +
                                       (error ? "; " + error->diagnostic : ""),
                                   errno};
            }
            return error;
        }
        if (stop.stop_requested())
            return cancelled();
        if (effect == Effect::Retire) {
            if (auto error = save("retiring"))
                return error;
            for (auto child :
                 {std::string("plugins/community"), "packages/previous/plugin/" + id}) {
                auto current = directory(base.get(), child);
                if (std::holds_alternative<Failure>(current))
                    return std::get<Failure>(transfer::move(current));
                auto actual = std::get<Descriptor>(transfer::move(current));
                auto expected = child == "plugins/community" ? community.get() : archive.get();
                struct stat a{}, b{};
                if (!actual.valid() && expected < 0)
                    continue;
                if (!actual.valid() || expected < 0 || ::fstat(actual.get(), &a) ||
                    ::fstat(expected, &b) || a.st_dev != b.st_dev || a.st_ino != b.st_ino)
                    return Failure{"Plugin retirement parent changed", ESTALE};
            }
            if (auto error = retire())
                return error;
            return save("forgetting");
        }
        if (effect != Effect::Intent && effect != Effect::Finalize)
            return Failure{"Invalid removal worker action", EINVAL};
        pd::Owner db;
        if (auto status = db.configure_preferences(root + "/pal.sqlite3"); !status.ok())
            return Failure{"Plugin settings unavailable", status.system};
        auto row =
            db.installation(id, root + "/plugins/community/" + id, effect == Effect::Finalize);
        if (!row.status.ok())
            return Failure{"Plugin registration unavailable or changed", row.status.system};
        if (effect == Effect::Intent) {
            auto pref = db.apply(pd::PreferenceGet{key});
            if (!pref.status.ok())
                return Failure{"Retained plugin settings unavailable", pref.status.system};
            if (pref.preference)
                retained.emplace(*transfer::move(pref).preference);
            else
                retained.reset();
            if (!row.rows.empty() && (!retained || !previous.contains("operation") ||
                                      previous["operation"] != "uninstall")) {
                auto* installed_row = &row.rows.front();
                auto parsed = ir::parse_json(installed_row->config);
                auto* config = std::get_if<Json>(&parsed);
                if (!config || !config->is_object())
                    return Failure{"Invalid plugin configuration", EINVAL};
                Json setting = {{"enabled", installed_row->enabled},
                                {"config", std::get<Json>(transfer::move(parsed))}};
                changed_preference = true;
                if (auto error = update_preference(&db, key, setting.dump()))
                    return Failure{error->diagnostic, error->system};
            }
            wire_json::put(&record, "error", "");
            return save("detaching");
        }
        if (record["purge_data"] == true)
            if (auto failure = purge(stop))
                return failure;
        record.erase("pending_cleanup");
        record.erase("recovery_hint");
        record.erase("cleanup_plugin_id");
        wire_json::put(&record, "cleanup_pending", false);
        wire_json::put(&record, "status", "uninstalled");
        wire_json::put(&record, "data_retained", record["purge_data"] != true);
        return save("complete");
    };
    if (auto error = apply(transfer::move(cause)))
        return {ticket, *transfer::move(error)};
    return {ticket, Success{}};
}
}
