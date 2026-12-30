#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "pal_native/read_range.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sidecar_catalogue.hpp"
#include "scoped_models.hpp"
#include "../persistence/io.hpp"
#include "../persistence/archive_layout.hpp"
#include "../config/package_prepare.hpp"
#include "pal_native/json_tokens.hpp"
#include <filesystem>
#include <cctype>
#include <charconv>
#include <sys/socket.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
namespace pal::native_v1::bootstrap::sidecar_host {
namespace {
namespace fs = std::filesystem;
constexpr std::string_view protocol = "pal.sidecar.v1";
constexpr std::size_t bound = 1048576;

bool text(Json const* object, std::string_view key, std::size_t limit) noexcept {
    auto field = object->find(key);
    if (field == object->end() || !field->is_string())
        return false;
    auto const* name = &field->get_ref<std::string const&>();
    return name->size() <= limit && name->find('\0') == std::string::npos &&
           name->find_first_not_of(" \t\r\n") != std::string::npos;
}
bool text(Json const* object, std::string_view key) noexcept {
    return text(object, key, 16384);
}

bool one_of(Json const* object, std::string_view key,
            std::initializer_list<std::string_view> allowed) noexcept {
    auto it = object->find(key);
    return it != object->end() && it->is_string() &&
           std::ranges::find(allowed, it->get_ref<std::string const&>()) != allowed.end();
}
bool valid_id(std::string_view name) noexcept {
    return !name.empty() && name.size() <= 96 &&
           name.find_first_not_of(
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == name.npos;
}
bool valid_tool(Json const* tool, bool trusted) noexcept {
    if (!scheduling_valid(tool))
        return false;
    for (auto key : {"alias", "canonical", "description", "use_when", "do_not_use_when", "summary",
                     "domain", "module_id", "namespace"})
        if (!text(tool, key))
            return false;
    if (!tool->contains("family") || !(*tool)["family"].is_string())
        return false;
    if (!trusted && (tool->contains("isolated_transform") || !tool->contains("context_purpose") ||
                     (*tool)["context_purpose"] == "prompt_context"))
        return false;
    if (!valid_id((*tool)["alias"].get_ref<std::string const&>()) ||
        !one_of(tool, "mode", {"direct", "indirect"}) ||
        (!trusted && (*tool)["mode"] != "indirect") ||
        !one_of(tool, "consent", {"none", "required", "on_request"}) ||
        !one_of(
            tool, "effect",
            {"none", "local_read", "local_write", "external_read", "external_write", "control"}) ||
        !one_of(tool, "retry_policy", {"automatic", "reconcile_first", "never_automatic"}) ||
        !one_of(tool, "context_purpose", {"tool_output", "prompt_context"}) ||
        !tool->contains("requires_approval") || !(*tool)["requires_approval"].is_boolean() ||
        !tool->contains("input_schema") || !one_of(&(*tool)["input_schema"], "type", {"object"}))
        return false;
    for (auto key : {"tags", "next_tool_hints", "examples"})
        if (!tool->contains(key) || !(*tool)[key].is_array())
            return false;
    auto* tags = &(*tool)["tags"];
    if (!read_range::all(tags->begin(), tags->end(),
                         [](Json const* tag) { return tag->is_string(); }))
        return false;
    if (auto aliases = tool->find("domain_aliases"); aliases != tool->end()) {
        if (!aliases->is_array() || aliases->size() > 8)
            return false;
        for (auto word = (*aliases).cbegin(); word != (*aliases).cend(); ++word) {
            if (!word->is_string())
                return false;
            auto const* key = &word->get_ref<std::string const&>();
            if (key->empty() || key->size() > 320 || key->front() == ' ' || key->back() == ' ' ||
                key->find("  ") != key->npos ||
                key->find_first_of("_-ABCDEFGHIJKLMNOPQRSTUVWXYZ") != key->npos ||
                std::ranges::any_of(*key, [](unsigned char ch) { return ch < 32 || ch == 127; }))
                return false;
        }
    }
    if (auto policy = tool->find("isolated_transform"); policy != tool->end()) {
        if ((*tool)["mode"] != "indirect" || !policy->is_object() || policy->size() != 2 ||
            !policy->contains("output_tokens") ||
            !(*policy)["output_tokens"].is_number_unsigned() || !policy->contains("temperature") ||
            !(*policy)["temperature"].is_number())
            return false;
    }
    for (auto key :
         {"resident_management", "resident_recall", "resident_mutation", "inspect_registry"})
        if (tool->contains(key))
            return false;
    return true;
}
bool compatible_tools(Json const* row) {
    auto version = row->find("tool_result_api");
    return ((*row)["tools"].empty() && !row->contains("projection")) ||
           (version != row->end() && version->is_number_unsigned() && *version == 3);
}
bool authorized(Json const* row, std::string_view id, bool trusted) noexcept {
    if (!row->is_object() || !row->contains("protocol") || (*row)["protocol"] != protocol ||
        !row->contains("provider") || (*row)["provider"] != id || !row->contains("tools") ||
        !(*row)["tools"].is_array() || (*row)["tools"].size() > 256)
        return false;
    for (auto [field, value] : row->items()) {
        if (field == "tool_result_api" && value.is_number_unsigned())
            continue;
        if (field == "tools" || field == "protocol" || field == "provider")
            continue;
        if (field == "continuous" || field == "observations" || field == "tool_observations" ||
            field == "tasks" || field == "projection" || field == "artifacts") {
            if (value != true)
                return false;
        } else if (field == "search_rank") {
            if (!value.is_array() || value.size() != 3 || !value[2].is_array())
                return false;
        } else if (field == "provides" || field == "consumes") {
            if (!value.is_array() || value.size() > 32)
                return false;
            std::set<std::string> services;
            for (auto name = value.cbegin(); name != value.cend(); ++name) {
                if (!name->is_string())
                    return false;
                auto const* key = &name->get_ref<std::string const&>();
                if (key->empty() || key->size() > 96 ||
                    key->find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") !=
                        key->npos ||
                    !services.insert(*key).second)
                    return false;
            }
        } else if (field == "deadline_peer" && trusted) {
            if (!row->contains("deadline") || !text(row, field, 96) || !row->contains("consumes") ||
                !(*row)["consumes"].is_array() ||
                std::ranges::find((*row)["consumes"], value) == (*row)["consumes"].end())
                return false;
        } else if (field == "execution_surface" && trusted) {
            if (!value.is_string())
                return false;
        } else if (field == "controls") {
            if (!value.is_object() || !value.contains("owner") || value["owner"] != id)
                return false;
        } else if (trusted && (field == "developer_guides" || field == "deadline" ||
                               field == "turn_destinations")) {
            if (!value.is_array())
                return false;
        } else
            return false;
    }
    auto* tools = &(*row)["tools"];
    return read_range::all(tools->begin(), tools->end(),
                           [trusted](auto const* tool) { return valid_tool(tool, trusted); });
}
struct LaunchPaths {
    std::string root, site, python;
    Plan prepare(ToolServiceProviders::Candidate installed, Json settings, bool physical) const {
        auto const* id = &installed.id;
        auto third = installed.community_observer || installed.execution_extension;
        auto directory = physical ? root + "/channel/providers/" + *id
                         : third  ? root + "/plugins/community/" + *id
                                  : site + "/pal/plugins_builtin/" + *id;
        if (!launch::canonical_source(directory))
            return "invalid plugin code root: " + *id;
        auto desc = read_object(directory + "/sidecar.json");
        if (!desc || !authorized(&*desc, *id, !third || installed.execution_extension))
            return "missing or invalid pal.sidecar.v1 declaration: " + *id;
        if (desc->contains("controls") && !installed.controls)
            return "command contribution not granted: " + *id;
        if (installed.execution_extension != desc->contains("execution_surface"))
            return "missing or unexpected execution slot";
        if (physical && (!desc->contains("continuous") || !(*desc)["tools"].empty()))
            return "invalid channel contract: " + *id;
        if (!settings.is_object())
            return "invalid host grant: " + *id;
        bool workflow_memory = false, scheduled_archive = false;
        if (!physical && !third && desc->contains("tasks")) {
            for (auto key : {"workflow_memory", "scheduled_archive"}) {
                auto field = settings.find(key);
                if (field == settings.end())
                    continue;
                if (!field->is_boolean())
                    return "invalid task data grant: " + *id;
                (std::string_view(key) == "workflow_memory" ? workflow_memory : scheduled_archive) =
                    field->get<bool>();
                settings.erase(field);
            }
        }
        std::string entry;
        if (auto field = settings.find("entry"); field != settings.end()) {
            if (!field->is_string())
                return "invalid plugin entry";
            entry.assign(field->get<std::string>());
            if (!entry.ends_with(".py") || !valid_id(entry.substr(0, entry.size() - 3)))
                return "invalid plugin entry";
            settings.erase(field);
        }
        std::map<std::string, std::string> deferred;
        if (auto field = settings.find("on_request"); field != settings.end()) {
            if (!field->is_object() || !desc->contains("consumes"))
                return "missing service declaration: " + *id;
            for (auto [service, target] : field->items()) {
                auto name = target.is_string() ? target.get<std::string>() : std::string{};
                if (!valid_id(name.starts_with("channel.") ? name.substr(8) : name) ||
                    target == *id ||
                    std::ranges::find((*desc)["consumes"], Json(service)) ==
                        (*desc)["consumes"].end())
                    return "invalid service binding: " + *id;
                deferred.emplace(service, target.get<std::string>());
            }
            settings.erase(field);
        }
        bool native = false;
        if (auto field = settings.find("launcher"); field != settings.end()) {
            if (*field != "native" && *field != "python")
                return "unsupported plugin launcher: " + *id;
            native = *field == "native";
            settings.erase(field);
        }
        bool continuous = desc->contains("continuous") || desc->contains("observations") ||
                          desc->contains("tasks") || desc->contains("deadline");
        std::string path = "/usr/bin:/bin";
        if (auto dirs = settings.find("executable_directories"); dirs != settings.end()) {
            if (!dirs->is_array() || dirs->size() > 16)
                return "invalid executable directory list";
            for (auto entry = (*dirs).cbegin(); entry != (*dirs).cend(); ++entry) {
                if (!entry->is_string())
                    return "invalid executable directory";
                auto value = entry->get<std::string>();
                struct stat s{};
                if (!launch::canonical_source(value) || value.find(':') != value.npos ||
                    ::lstat(value.c_str(), &s) || !S_ISDIR(s.st_mode) || s.st_mode & 0022)
                    return "untrusted executable directory";
                path += ":" + value;
            }
            settings.erase(dirs);
        }
        bool network = false;
        if (auto grant = settings.find("network"); grant != settings.end()) {
            if (!grant->is_boolean())
                return "invalid plugin network grant";
            network = grant->get<bool>();
            settings.erase(grant);
        }
        auto configured = launch::configure(settings, continuous);
        if (!std::holds_alternative<launch::Policy>(configured))
            return "invalid plugin process policy: " + *id;
        auto policy = std::get<launch::Policy>(configured);
        auto sandbox = policy.sandbox == launch::Sandbox::platform;
        launch::Grants grants;
        grants.network = network;
        auto private_folder = [](std::string path) noexcept {
            if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST)
                return false;
            struct stat s{};
            return launch::canonical_source(path) && !::lstat(path.c_str(), &s) &&
                   S_ISDIR(s.st_mode) && s.st_uid == ::geteuid() && (s.st_mode & 0077) == 0;
        };
        auto store = root + "/sidecars/" + (physical ? "channel." : "") + *id;
        if (!private_folder(root + "/sidecars") || !private_folder(store))
            return "unsafe private data directory: " + *id;
        if (sandbox) {
            grants.mounts.push_back({directory, "/pal/plugin"});
            grants.mounts.push_back({store, "/pal/state", true});
        }
        if (!entry.empty() && native)
            return "incompatible plugin entry";
        std::string script = !entry.empty() ? "/" + entry
                             : native       ? "/sidecar"
                             : physical     ? "/channel_host.py"
                                            : "/sidecar.py";
        if (!launch::canonical_source(directory + script))
            return "invalid plugin executable: " + *id;
        auto target = (sandbox ? std::string("/pal/plugin") : directory) + script;
        plugin_child::Launch cmd;
        cmd.session_leader = true;
        if (sandbox && path != "/usr/bin:/bin")
            return "external executable directory outside sandbox";
        if (!sandbox)
            cmd.environment.assign(
                {"PATH=" + path, "HOME=" + store, "PAL_PLUGIN_STATE=" + store, "LC_ALL=C.UTF-8"});
        // Only the admitted task owner gets the durable result exchange. It
        // cannot read the rest of the resident's data directory through this mount.
        if (!physical && !third && desc->contains("tasks")) {
            auto inbox = root + "/sidecars/.inbox";
            if (!private_folder(inbox))
                return "background receipt directory unavailable";
            struct stat previous{};
            if (!::lstat((root + "/data/background-inbox.sqlite3").c_str(), &previous) ||
                errno != ENOENT)
                return "legacy background inbox requires offline migration";
            if (sandbox)
                grants.mounts.push_back({inbox, "/pal/inbox", true});
            else
                cmd.environment.push_back("PAL_BACKGROUND_INBOX=" + inbox);
            if (scheduled_archive) {
                auto data = root + "/data";
                auto archive = data + "/conversation-history";
                auto layout = persistence::archive_outbox::prepare_daily_reader(root);
                if (layout.code != persistence::archive_outbox::Code::ok)
                    return "conversation archive layout unavailable (code " +
                           std::to_string(static_cast<int>(layout.code)) + ", system " +
                           std::to_string(layout.system) + ")";
                if (!launch::canonical_source(archive) || ::access(archive.c_str(), R_OK | X_OK))
                    return "conversation archive unavailable";
                if (sandbox)
                    grants.mounts.push_back({archive, "/pal/archive"});
                else
                    cmd.environment.push_back("PAL_SCHEDULED_ARCHIVE=" + archive);
            }
        }
        // Dreaming maintains the store. The task owner needs the catalogue for
        // generation pins only when explicitly enabled. Neither gets pal.sqlite3.
        if ((!physical && !third && *id == "dreaming") || workflow_memory) {
            auto storage = root + "/memory";
            if (!launch::canonical_source(storage))
                return "memory workspace unavailable";
            if (sandbox)
                grants.mounts.push_back({storage, "/pal/memory", true});
            else
                cmd.environment.push_back("PAL_MEMORY_STORE=" + storage);
        }
        if (sandbox && launch::container_platform) {
            grants.interpreter.assign(python);
            grants.relay.assign(site + "/pal/plugins/docker_relay.py");
            if (!launch::canonical_source(grants.relay))
                return "Docker relay unavailable";
        }
        // Pin the host SDK first. Imports owned by the attachment must then
        // precede stale wheels of the same name in the interpreter's site.
        static constexpr char python_entry[] =
            "import sys,runpy,os;lib,sites,script=sys.argv[1:];sys.argv=[script];"
            "os.set_inheritable(3,False);os.set_inheritable(4,False);"
            "sys.path[:0]=[lib,sites];import pal;sys.path.insert(1,os.path.dirname(script));"
            "os.chdir(os.environ['PAL_PLUGIN_STATE']);runpy.run_path(script,run_name='__main__')";
        if (native)
            cmd.image.assign(transfer::move(target));
        else if (sandbox && launch::container_platform) {
            cmd.image.assign("/opt/pal/bin/python");
            cmd.arguments.assign({"-I", "-B", "-c", python_entry, "/opt/pal/lib/pal-native",
                                  transfer::move(target)});
        } else {
            auto prefix = fs::path(python).parent_path().parent_path().string();
            if (!launch::canonical_source(prefix) || !launch::canonical_source(site))
                return "untrusted plugin runtime root";
            auto lib = prefix + "/lib/pal-native";
            if (sandbox) {
                grants.mounts.push_back({prefix, "/pal/runtime"});
                if (!site.starts_with(prefix + "/"))
                    grants.mounts.push_back({site, "/pal/site"});
            }
            auto mapped = sandbox ? "/pal/runtime" + python.substr(prefix.size()) : python;
            auto sdk = sandbox ? (site.starts_with(prefix + "/")
                                      ? "/pal/runtime" + site.substr(prefix.size())
                                      : "/pal/site")
                               : site;
            cmd.image.assign(transfer::move(mapped));
            cmd.arguments.assign({"-I", "-B", "-c", python_entry,
                                  sandbox ? "/pal/runtime/lib/pal-native" : lib,
                                  transfer::move(sdk), transfer::move(target)});
        }
        Declaration spec{*id, *transfer::move(desc), transfer::move(cmd), policy,
                         transfer::move(grants)};
        spec.on_request.merge(deferred);
        // Only this installed owner has the Manager's 600 s durable drain.
        // Upgrade the deadline after the transport confirms Shutdown.
        if (!physical && !third && spec.contract.contains("tasks"))
            spec.shutdown_timeout = 605000;
        return Provider{transfer::move(spec),
                        (third ? "pal.community." : "pal.plugins_builtin.") + *id + ".native_tools",
                        std::exchange(installed.dependencies, {}), !third, installed.enabled};
    }
};
}
static std::optional<std::string> read_resource(std::string path) noexcept {
    persistence::Descriptor file(::pal::native_v1::posix::open_file(
        path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat meta{};
    if (!file.valid() || ::fstat(file.get(), &meta) || !S_ISREG(meta.st_mode) ||
        meta.st_size <= 0 || static_cast<std::uint64_t>(meta.st_size) > bound)
        return {};
    std::string raw(static_cast<size_t>(meta.st_size), '\0');
    for (size_t offset = 0; offset < raw.size();) {
        auto count = ::read(file.get(), raw.data() + offset, raw.size() - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return {};
        offset += static_cast<size_t>(count);
    }
    char extra;
    if (::read(file.get(), &extra, 1) != 0 || file.close())
        return {};
    return raw;
}
std::optional<Json> read_object(std::string path) noexcept {
    auto bytes = read_resource(transfer::move(path));
    if (!bytes ||
        !std::holds_alternative<ir::JsonObjectMembers>(ir::split_json_object_strict(*bytes)))
        return {};
    auto* raw = &*bytes;
    auto object = ir::parse_json(*raw);
    if (auto* json = std::get_if<Json>(&object); json && json->is_object())
        return std::get<Json>(transfer::move(object));
    return {};
}
std::variant<Declaration, std::string> channel_launch(std::string root,
                                                      LanguageRuntimeOptions runtime,
                                                      std::string id,
                                                      std::string version) noexcept {
    if (id.empty() || id.size() > 128 || !std::isalnum(static_cast<unsigned char>(id.front())) ||
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") !=
            id.npos)
        return "invalid channel owner";
    auto site = read_range::first(
        runtime.search_paths.begin(), runtime.search_paths.end(),
        [](auto const* path) { return ::access((*path + "/pal/__init__.py").c_str(), F_OK) == 0; });
    if (site == runtime.search_paths.end())
        return "no installed channel SDK";
    auto path = root + "/config/native_tool_providers.json";
    auto settings = Json::object();
    if (::access(path.c_str(), F_OK) == 0) {
        auto config = read_object(path);
        if (!config)
            return "channel grant unavailable";
        if (config->contains("channels")) {
            auto* channels = &(*config)["channels"];
            if (!channels->is_object())
                return "invalid channel grant";
            if (channels->contains(id))
                wire_json::replace(&settings, (*channels)[id]);
        }
    }
    ToolServiceProviders::Candidate channel{transfer::move(id), transfer::move(version)};
    auto item = LaunchPaths{transfer::move(root), *site, runtime.python_executable}.prepare(
        transfer::move(channel), transfer::move(settings), true);
    if (std::holds_alternative<std::string>(item))
        return std::get<std::string>(transfer::move(item));
    return std::get<Provider>(transfer::move(item)).spec;
}
Plan recheck(Installation const* state, ToolServiceProviders::Candidate const* owner,
             bool discovered) noexcept {
    auto const* id = &owner->id;
    if (!valid_id(*id))
        return "invalid service id";
    auto config = read_object(state->root + "/config/native_tool_providers.json");
    if (!config || !config->contains("protocol") || (*config)["protocol"] != protocol ||
        !config->contains("providers") || !(*config)["providers"].is_object() ||
        !(*config)["providers"].contains(*id))
        return "missing plugin grant: " + *id;
    if (discovered) {
        auto manifest =
            config::packages::distribution_manifest({state->site + "/pal/plugins_builtin"}, *id);
        auto* row = std::get_if<config::packages::BuiltinManifest>(&manifest);
        if (!row || row->version != owner->version)
            return "installed service version mismatch: " + *id;
    }
    auto candidate =
        LaunchPaths{state->root, state->site, state->runtime.python_executable}.prepare(
            *owner, (*config)["providers"][*id], false);
    if (*id == state->tasks && state->model_access && std::holds_alternative<Provider>(candidate)) {
        auto* spec = &std::get<Provider>(candidate).spec;
        auto models = state->root + "/sidecars/.models";
        if (spec->policy.sandbox == launch::Sandbox::platform)
            spec->grants.mounts.push_back({models, "/pal/models"});
        else
            spec->command.environment.push_back("PAL_TASK_MODELS=" + models);
    }
    if (auto* p = std::get_if<Provider>(&candidate)) {
        auto current = state->grants.find(*id);
        auto const* contract = &p->spec.contract;
        if (!compatible_tools(contract))
            return "plugin " + *id + " requires tool_result_api 3";
        for (auto const* name : {"tasks", "tool_observations", "execution_surface", "consumes",
                                 "provides", "projection"}) {
            auto previous =
                current != state->grants.end() && current->second.spec.contract.contains(name);
            if (previous != contract->contains(name) ||
                (previous && current->second.spec.contract[name] != (*contract)[name]))
                return "changed service topology: " + *id;
        }
        auto direct = [](Json const* declaration) {
            Json entries = Json::array();
            auto* tools = &(*declaration)["tools"];
            for (auto t = tools->begin(); t != tools->end(); ++t)
                if ((*t)["mode"] == "direct")
                    entries.push_back({(*t)["alias"], (*t)["canonical"], (*t)["description"],
                                       (*t)[t->contains("provider_schema") ? "provider_schema"
                                                                           : "input_schema"]});
            return entries;
        };
        if ((current == state->grants.end()
                 ? Json::array()
                 : direct(&current->second.spec.contract)) != direct(contract))
            return "cannot replace the frozen direct tool surface: " + *id;
    }
    return candidate;
}
std::variant<Declaration, std::string> tokenizer_launch(std::string root,
                                                        LanguageRuntimeOptions runtime) noexcept {
    auto site = read_range::first(
        runtime.search_paths.begin(), runtime.search_paths.end(),
        [](auto const* dir) { return ::access((*dir + "/pal/__init__.py").c_str(), F_OK) == 0; });
    if (site == runtime.search_paths.end())
        return "missing installed tokenizer SDK";
    auto policy = Json::object();
    auto path = root + "/config/native_tool_providers.json";
    if (!::access(path.c_str(), F_OK)) {
        auto config = read_object(path);
        if (!config)
            return "unreadable tokenizer settings";
        if (config->contains("tokenizer"))
            wire_json::replace(&policy, (*config)["tokenizer"]);
    }
    ToolServiceProviders::Candidate tokenizer{"archive_terms", "1"};
    auto plan = LaunchPaths{transfer::move(root), *site, runtime.python_executable}.prepare(
        transfer::move(tokenizer), transfer::move(policy), false);
    if (std::holds_alternative<std::string>(plan))
        return std::get<std::string>(transfer::move(plan));
    auto spec = std::get<Provider>(transfer::move(plan)).spec;
    if (spec.contract.size() != 3 || !spec.contract["tools"].empty())
        return "tokenizer cannot declare unrelated capabilities";
    return spec;
}
Inventory discover(std::string root, LanguageRuntimeOptions runtime,
                   ToolFacetMount mount) noexcept {
    auto config = read_object(root + "/config/native_tool_providers.json");
    if (!config || !config->contains("protocol") || (*config)["protocol"] != protocol ||
        !config->contains("providers") || !(*config)["providers"].is_object())
        return "requires host configuration pal.sidecar.v1; rebuild legacy tool packages before mounting";
    for (auto [key, value] : config->items())
        if (key != "protocol" && key != "providers" && key != "channels" && key != "links" &&
            key != "management" && key != "execution" && key != "memory" &&
            key != "memory_writes" && key != "tokenizer" && key != "role" && key != "role_models")
            return "unknown host configuration field";
    std::string site;
    for (auto path = runtime.search_paths.cbegin(); path != runtime.search_paths.cend(); ++path)
        if (::access((*path + "/pal/__init__.py").c_str(), F_OK) == 0) {
            site.assign(*path);
            break;
        }
    if (site.empty())
        return "no installed SDK";
    Installation result{.root = root,
                        .site = site,
                        .runtime = runtime,
                        .candidates = std::exchange(mount.services.candidates, {})};
    auto core = read_object(site + "/pal/execution/native_core.json");
    if (!core)
        return "missing host declaration table";
    if (!core->contains("domain_aliases") || !(*core)["domain_aliases"].is_object())
        return "invalid host domain vocabulary";
    for (auto [alias, domain] : (*core)["domain_aliases"].items()) {
        if (alias.empty() || !domain.is_string() || domain.empty())
            return "invalid host domain alias";
        result.vocabulary.emplace(alias, domain.get<std::string>());
    }
    if (config->contains("role")) {
        // The per-assignment image is fixed. No provider, path, transport,
        // environment variable name or resident administrative tool is selectable.
        auto const* capabilities = &(*config)["role"];
        if (config->size() != 3 || !(*config)["providers"].empty() || !capabilities->is_array() ||
            capabilities->empty() || capabilities->size() > 3 || !result.candidates.empty())
            return "invalid assignment roster";
        bool limited = capabilities->size() == 1 && capabilities->front() == "skill";
        std::set<std::string> seen;
        for (auto scope = (*capabilities).cbegin(); scope != (*capabilities).cend(); ++scope)
            if ((*scope != "skill" && *scope != "workspace" && *scope != "workflow") ||
                !seen.insert(scope->get<std::string>()).second)
                return "invalid assignment service";
        auto* sandboxed = std::getenv("PAL_BUNSHIN_SANDBOXED");
        if (!limited && (!sandboxed || std::string_view(sandboxed) != "1" ||
                         !launch::canonical_source(root + "/role_pack.json")))
            return "assignment capabilities require a sandboxed role pack";
        plugin_child::Launch cmd;
        cmd.session_leader = true;
        cmd.image.assign(runtime.python_executable);
        cmd.environment.assign({"PAL_PLUGIN_STATE=" + root,
                                "PAL_ROLE_SERVICES=" + capabilities->dump(), "LC_ALL=C.UTF-8"});
        if (!limited) {
            // The supervisor already selected the exact shielded files. Only the
            // fixed workspace service may use its private editor socket. Remap it
            // past Portal and peer control, never into an arbitrary plugin or tool.
            if (auto* inherited = std::getenv("PAL_BWRAP_COMPANION_FD");
                inherited && seen.contains("workspace")) {
                std::string_view value(inherited);
                int fd = -1, type{};
                auto end = value.data() + value.size();
                auto number = std::from_chars(value.data(), end, fd);
                // getpeername may truncate the peer name. Only the family is required.
                sockaddr address{};
                socklen_t size = sizeof(address), bytes = sizeof(type);
                if (number.ec != std::errc{} || number.ptr != end || fd < 3 ||
                    ::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &bytes) ||
                    type != SOCK_SEQPACKET || ::getpeername(fd, &address, &size) ||
                    size < offsetof(sockaddr, sa_data) || address.sa_family != AF_UNIX ||
                    !posix::close_on_exec(fd))
                    return "invalid private assignment editor capability";
                cmd.assignment_fd = fd;
                cmd.environment.emplace_back("PAL_BWRAP_COMPANION_FD=5");
            }
            // The sandbox's read-only Git shim uses /usr/bin/python3 and the
            // installed msgpack package. Never forward the host's PYTHONPATH.
            cmd.environment.push_back("PYTHONPATH=" + site);
            cmd.environment.emplace_back("PAL_DATABASE_READ_ONLY=1");
            cmd.environment.emplace_back("PYTHONDONTWRITEBYTECODE=1");
            for (auto key : {"PAL_BUNSHIN_SANDBOXED", "PAL_BUNSHIN_RUNTIME_ROOT",
                             "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN", "PAL_BUNSHIN_WEB_BROKER", "PATH",
                             "HOME", "TMPDIR", "GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL",
                             "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL"})
                if (auto* value = std::getenv(key))
                    cmd.environment.emplace_back(std::string(key) + "=" + value);
        }
        auto lib = fs::path(runtime.python_executable).parent_path().parent_path().string() +
                   "/lib/pal-native";
        if (::access((lib + "/_pal_sidecar.so").c_str(), R_OK))
            for (auto p = runtime.search_paths.cbegin(); p != runtime.search_paths.cend(); ++p)
                if (!::access((*p + "/_pal_sidecar.so").c_str(), R_OK)) {
                    lib.assign(*p);
                    break;
                }
        if (!launch::canonical_source(lib + "/_pal_sidecar.so") ||
            !launch::canonical_source(site + "/pal/bunshin/sidecar.py"))
            return "role adapter not installed";
        cmd.arguments.assign(
            {"-I", "-B", "-c",
             "import sys,runpy,os;sys.path[:0]=sys.argv[1:];sys.argv=['sidecar'];os.set_inheritable(3,False);os.set_inheritable(4,False);runpy.run_module('pal.bunshin.sidecar',run_name='__main__')",
             lib, site});
        Declaration scoped{"role", Json{}, transfer::move(cmd), {launch::Residency::resident}, {}};
        scoped.scoped_manifest = [](Json const* live) {
            if (!authorized(live, "role", true) || !compatible_tools(live))
                return false;
            for (auto [key, _] : live->items())
                if (key != "tool_result_api" && key != "tools" && key != "search_rank" &&
                    key != "protocol" && key != "provider" && key != "developer_guides")
                    return false;
            return true;
        };
        result.grants.emplace("role", Provider{transfer::move(scoped), {}, {}, true, true});
        return result;
    }
    struct stat role{};
    if (!::lstat((root + "/role_pack.json").c_str(), &role) || errno != ENOENT)
        return "a role cannot open host tools";
    auto valid_host = [core = &*core](std::string name) {
        if (!core->contains(name))
            return false;
        auto const* table = &(*core)[name];
        if (!table->contains("tools") || !(*table)["tools"].is_array() ||
            !table->contains("search_rank") || !(*table)["search_rank"].is_array() ||
            (*table)["search_rank"].size() != 3 || !(*table)["search_rank"][2].is_array() ||
            !table->contains("developer_guides") || !(*table)["developer_guides"].is_array())
            return false;
        auto* tools = &(*table)["tools"];
        for (auto t = tools->begin(); t != tools->end(); ++t)
            if (!text(&*t, "alias") || !text(&*t, "canonical") || !text(&*t, "mode") ||
                !text(&*t, "description") || !t->contains("input_schema"))
                return false;
        return true;
    };
    if (config->contains("management")) {
        if (!(*config)["management"].is_boolean())
            return "invalid host management setting";
        if ((*config)["management"] == true) {
            if (!valid_host("management"))
                return "missing host management contract";
            wire_json::replace(&result.host_tools,
                               std::exchange((*core)["management"]["tools"], {}));
            wire_json::replace(&result.host_rank,
                               std::exchange((*core)["management"]["search_rank"], {}));
        }
    }
    for (auto name : {"memory", "memory_writes"}) {
        if (!config->contains(name))
            continue;
        auto* selected = &(*config)[name];
        if (!selected->is_boolean())
            return "invalid memory tool selection";
        if (*selected == false)
            continue;
        std::error_code ec;
        auto role = fs::symlink_status(root + "/role_pack.json", ec);
        if (role.type() != fs::file_type::not_found ||
            (ec && ec != std::errc::no_such_file_or_directory))
            return "memory tools unavailable in roles";
        if (!valid_host(name))
            return "missing host memory declaration";
        auto* table = &(*core)[name];
        auto* source_tools = &(*table)["tools"];
        for (auto tool = source_tools->begin(); tool != source_tools->end(); ++tool)
            result.host_tools.push_back(std::exchange(*tool, {}));
        auto* guides = &(*table)["developer_guides"];
        for (auto it = guides->begin(); it != guides->end(); ++it) {
            auto guide = std::exchange(*it, {});
            if (!text(&guide, "text"))
                return "invalid memory guide";
            auto* payload = &guide["text"].get_ref<std::string&>();
            constexpr std::string_view marker = "\"/__pal_runtime__/data/conversation-history\"";
            if (auto offset = payload->find(marker); offset != std::string::npos)
                payload->replace(offset, marker.size(),
                                 Json(root + "/data/conversation-history").dump());
            result.host_guides.push_back(transfer::move(guide));
        }
        auto* rank = &(*table)["search_rank"];
        if (result.host_rank.is_null())
            wire_json::replace(&result.host_rank, std::exchange(*rank, {}));
        else {
            if ((*rank)[1] != result.host_rank[1])
                return "memory search policy mismatch";
            for (auto row = (*rank)[2].begin(); row != (*rank)[2].end(); ++row)
                result.host_rank[2].push_back(std::exchange(*row, {}));
        }
    }
    if (auto execution = config->find("execution"); execution != config->end()) {
        if (!execution->is_boolean())
            return "invalid host execution setting";
        if (*execution == true) {
            if (!valid_host("execution"))
                return "missing host execution declarations";
            std::error_code ec;
            auto role = fs::symlink_status(root + "/role_pack.json", ec);
            if (role.type() != fs::file_type::not_found ||
                (ec && ec != std::errc::no_such_file_or_directory))
                return "requires scoped role execution";
            result.grants.emplace("execution", Provider{{"execution",
                                                         std::exchange((*core)["execution"], {}),
                                                         {},
                                                         {launch::Residency::resident},
                                                         {}},
                                                        {},
                                                        {},
                                                        true,
                                                        true,
                                                        [root](Loop loop) {
                                                            return make_execution_service(
                                                                transfer::move(loop), root);
                                                        }});
        }
    }
    LaunchPaths paths{root, site, runtime.python_executable};
    for (auto [id, grant] : (*config)["providers"].items()) {
        auto entry = std::ranges::find(result.candidates, id, &ToolServiceProviders::Candidate::id);
        if (!valid_id(id) || entry == result.candidates.end())
            return "plugin not in admitted roster: " + id;
        if (id == "checklist" && !entry->community_observer && !entry->execution_extension) {
            if (!grant.is_object() || !grant.empty() || !valid_host(id))
                return "invalid built-in checklist contract";
            result.grants.emplace(
                id, Provider{
                        {id, std::exchange((*core)[id], {}), {}, {launch::Residency::resident}, {}},
                        "pal.plugins_builtin." + id + ".native_tools",
                        entry->dependencies,
                        true,
                        entry->enabled,
                        [](Loop) { return make_checklist_service(); }});
            continue;
        }
        if (id == "execution")
            return "reserved provider identity";
        auto value = paths.prepare(*entry, grant, false);
        if (std::holds_alternative<std::string>(value))
            return std::get<std::string>(transfer::move(value));
        auto candidate = std::get<Provider>(transfer::move(value));
        if (!compatible_tools(&candidate.spec.contract) &&
            (entry->execution_extension || candidate.spec.contract.contains("tasks") ||
             candidate.spec.contract.contains("tool_observations")))
            return "plugin " + id + " requires tool_result_api 3";
        if (entry->execution_extension) {
            if (result.extension || !result.grants.contains("execution"))
                return "execution extension requires a dedicated host slot";
            auto host = read_resource(site + "/pal/execution/native_direct.json");
            auto resource = candidate.spec.contract["execution_surface"].get<std::string>();
            auto slash = resource.find('/');
            if (!host || slash == resource.npos || !valid_id(resource.substr(0, slash)) ||
                resource.substr(slash) != "/native_direct.json")
                return "invalid execution extension resource";
            auto file = root + "/plugins/community/" + id + "/" + resource;
            if (!launch::canonical_source(file))
                return "invalid execution extension resource path";
            result.extension.emplace(id, *transfer::move(host), transfer::move(file));
        }
        if (candidate.spec.contract.contains("tool_observations")) {
            if (!entry->execution_extension || !result.observations.empty())
                return "unexpected observation source";
            result.observations.assign(id);
        }
        if (candidate.spec.contract.contains("tasks")) {
            if (mount.owned_provider != candidate.entry || !result.tasks.empty())
                return "task owner not admitted";
            result.tasks.assign(id);
        }
        result.grants.emplace(id, transfer::move(candidate));
    }
    if (config->contains("role_models")) {
        if (result.tasks.empty())
            return "model grant requires a task owner";
        auto selection = (*config)["role_models"];
        if (!model_rows(root, selection))
            return "role model selection unavailable";
        auto models = root + "/sidecars/.models";
        struct stat dir{};
        if ((::mkdir(models.c_str(), 0700) && errno != EEXIST) ||
            !launch::canonical_source(models) || ::lstat(models.c_str(), &dir) ||
            !S_ISDIR(dir.st_mode) || dir.st_uid != ::geteuid() || (dir.st_mode & 0077))
            return "unsafe role catalogue directory";
        auto* task = &result.grants.at(result.tasks).spec;
        if (task->policy.sandbox == launch::Sandbox::platform)
            task->grants.mounts.push_back({models, "/pal/models"});
        else
            task->command.environment.push_back("PAL_TASK_MODELS=" + models);
        auto lib = fs::path(runtime.python_executable).parent_path().parent_path().string() +
                   "/lib/pal-native";
        plugin_child::Launch cmd;
        cmd.image.assign(runtime.python_executable);
        cmd.session_leader = true;
        cmd.environment.assign({"PATH=/usr/bin:/bin", "HOME=" + models,
                                "PAL_PLUGIN_STATE=" + models, "LC_ALL=C.UTF-8"});
        cmd.arguments.assign(
            {"-I", "-B", "-c",
             "import sys,runpy,os;sys.path[:0]=sys.argv[1:];sys.argv=['model-access'];os.set_inheritable(3,False);os.set_inheritable(4,False);runpy.run_module('pal.bunshin.role_authority',run_name='__main__')",
             lib, site});
        Json contract = {
            {"protocol", protocol}, {"provider", "model_access"}, {"tools", Json::array()}};
        auto setup = [selection = transfer::move(selection), root]() -> std::optional<std::string> {
            auto rows = model_rows(root, selection);
            if (!rows)
                return {};
            auto request = *transfer::move(rows);
            wire_json::put(&request, "secret_file", root + "/secrets.json");
            auto* records = &request["rows"];
            for (auto row = records->begin(); row != records->end(); ++row) {
                auto const* ref = &(*row)["credential_ref"];
                if (std::ranges::find(request["environment"], *ref) !=
                    request["environment"].end()) {
                    auto* value = std::getenv(ref->get_ref<std::string const&>().c_str());
                    if (!value || !*value || !utf8::valid_utf8(value))
                        return {};
                    wire_json::put(&*row, "environment_key", value);
                }
            }
            request.erase("environment");
            return request.dump();
        };
        result.model_access.emplace(Declaration{.id = "model_access",
                                                .contract = transfer::move(contract),
                                                .command = transfer::move(cmd),
                                                .policy = {launch::Residency::resident},
                                                .grants = {},
                                                .setup = transfer::move(setup)});
    }
    for (auto provider = result.grants.cbegin(); provider != result.grants.cend(); ++provider)
        for (auto dep = provider->second.dependencies.cbegin();
             dep != provider->second.dependencies.cend(); ++dep)
            if (!result.grants.contains(*dep))
                return "missing dependency grant: " + provider->first;
    if (auto list = config->find("links"); list != config->end()) {
        if (!list->is_array() || list->size() > 128)
            return "invalid link grants";
        std::set<Grant::Key> unique;
        for (auto row = (*list).cbegin(); row != (*list).cend(); ++row) {
            if (!row->is_object() || row->size() != 3 || !text(&*row, "consumer", 96) ||
                !text(&*row, "provider", 96) || !text(&*row, "service", 96))
                return "invalid plugin link";
            Grant link{(*row)["consumer"].get<std::string>(), (*row)["provider"].get<std::string>(),
                       (*row)["service"].get<std::string>()};
            auto declares = [grants = &result.grants,
                             service = &(*row)["service"]](std::string const* id, std::string key) {
                auto p = grants->find(*id);
                if (p == grants->end() || p->second.create ||
                    !p->second.spec.contract.contains(key))
                    return false;
                auto const* values = &p->second.spec.contract[key];
                return std::ranges::find(*values, *service) != values->end();
            };
            if (link.consumer == link.provider || !declares(&link.consumer, "consumes") ||
                !declares(&link.provider, "provides") || !unique.insert(link.key()).second)
                return "unauthorized peer binding";
            result.links.push_back(transfer::move(link));
        }
    }
    return result;
}
bool valid_view(Json const* view, std::string_view id) noexcept {
    return view->size() == 4 + view->contains("tool_result_api") && view->contains("search_rank") &&
           authorized(view, id, false) && compatible_tools(view);
}
// The copied provider contract owns the array. Compact it in order,
// moving only surviving rows after the first removal.
template <class Removed> static void remove_rows(Json* rows, Removed remove) {
    auto first = rows->begin();
    for (auto it = rows->begin(); it != rows->end(); ++it) {
        if (remove(&*it))
            continue;
        if (first != it)
            wire_json::replace(&*first, std::exchange(*it, {}));
        ++first;
    }
    if (first != rows->end())
        rows->erase(first, rows->end());
}
static void append_rows(Json* target, Json const* source) {
    for (auto it = source->begin(); it != source->end(); ++it)
        target->push_back(*it);
}
Compiled compile(Installation const* installation, std::map<std::string, Id> members, Id generation,
                 Projections const* views, std::string change) noexcept {
    Json document = {{"ok", true},
                     {"generation", generation},
                     {"expose_discovery_builtins", true},
                     {"tools", installation->host_tools},
                     {"manageable", Json::array()},
                     {"idle_probes", Json::object()},
                     {"dormant", Json::array()}};
    bool override = installation->extension && members.contains(installation->extension->id);
    if (installation->extension) {
        auto const* slot = &*installation->extension;
        auto const* tools = &installation->grants.at(slot->id).spec.contract["tools"];
        auto direct = Json::parse(slot->host, nullptr, false);
        if (!direct.is_array() || direct.empty())
            return "invalid host execution surface";
        for (auto name = direct.cbegin(); name != direct.cend(); ++name) {
            if (!name->is_object() || !name->contains("alias"))
                return "invalid direct tool";
            auto row = read_range::first(tools->begin(), tools->end(),
                                         [alias = &(*name)["alias"]](Json const* tool) {
                                             return (*tool)["alias"] == *alias;
                                         });
            if (row == tools->end() || (*row)["mode"] != "direct" ||
                !name->contains("input_schema") || !name->contains("description") ||
                !name->contains("canonical") || (*row)["canonical"] != (*name)["canonical"] ||
                (*row)["description"] != (*name)["description"] ||
                (*row)[row->contains("provider_schema") ? "provider_schema" : "input_schema"] !=
                    (*name)["input_schema"])
                return "Execution provider contract mismatch. Check the direct tool declaration.";
        }
        std::size_t declared = 0;
        for (auto t = tools->begin(); t != tools->end(); ++t)
            if ((*t)["mode"] == "direct")
                ++declared;
        if (declared != direct.size())
            return "Execution provider contract mismatch. Unexpected direct tools.";
        if (generation == 1 || change == slot->id) {
            auto offered = override && launch::canonical_source(slot->file)
                               ? read_resource(slot->file)
                               : std::optional<std::string>{};
            if (override && !offered)
                return "Missing execution provider surface.";
            wire_json::put(&document, "execution_extension",
                           {{"id", slot->id},
                            {"host", slot->host},
                            {"offered", offered ? *transfer::move(offered) : std::string{}}});
        }
    }
    std::map<std::string, std::string> owners;
    std::map<std::string, std::string> timers;
    Json rank = installation->host_rank;
    bool ranked = true;
    wire_json::put(&document, "developer_guides", installation->host_guides);
    for (auto entry = installation->grants.begin(); entry != installation->grants.end(); ++entry) {
        auto const* provider = &entry->second;
        if (!provider->entry.empty())
            document["manageable"].push_back(entry->first);
        bool mounted = members.contains(entry->first);
        Json merged;
        if (override && entry->first == "execution") {
            wire_json::replace(&merged, provider->spec.contract);
            auto* tools = &merged["tools"];
            std::set<std::string> removed;
            for (auto tool = (*tools).cbegin(); tool != (*tools).cend(); ++tool)
                if ((*tool)["mode"] == "direct")
                    removed.insert((*tool)["alias"].get<std::string>());
            remove_rows(tools, [](Json const* tool) { return (*tool)["mode"] == "direct"; });
            remove_rows(&merged["search_rank"][2], [removed = &removed](Json const* row) {
                return row->is_array() && !row->empty() && (*row)[0].is_string() &&
                       removed->contains(*(*row)[0].get_ptr<std::string const*>());
            });
        }
        if (mounted && provider->spec.contract.contains("projection")) {
            auto view = views->find({entry->first, members.find(entry->first)->second});
            if (view == views->end())
                return "missing projection: " + entry->first;
            wire_json::replace(&merged, provider->spec.contract);
            append_rows(&merged["tools"], &view->second["tools"]);
            if (!merged.contains("search_rank"))
                wire_json::put(&merged, "search_rank", view->second["search_rank"]);
            else {
                if (merged["search_rank"][1] != view->second["search_rank"][1])
                    return "incompatible projection ranking";
                append_rows(&merged["search_rank"][2], &view->second["search_rank"][2]);
            }
        }
        auto const* table = &(merged.is_null() ? provider->spec.contract : merged);
        if (mounted) {
            if (table->contains("controls")) {
                auto exposed = (*table)["controls"];
                wire_json::put(&exposed, "binding", members.at(entry->first));
                document["controls"].push_back(transfer::move(exposed));
            }
            if (table->contains("developer_guides"))
                append_rows(&document["developer_guides"], &(*table)["developer_guides"]);
            if (table->contains("turn_destinations"))
                wire_json::put(&document, "turn_destinations", true);
            if (table->contains("deadline_peer")) {
                for (auto grant = installation->links.cbegin(); grant != installation->links.cend();
                     ++grant)
                    if (grant->consumer == entry->first && members.contains(grant->provider) &&
                        grant->service == (*table)["deadline_peer"].get_ref<std::string const&>() &&
                        !timers.emplace(entry->first, grant->provider).second)
                        return "ambiguous service deadline grant";
            }
            if (table->contains("deadline") &&
                (timers.contains(entry->first) || table->contains("controls"))) {
                wire_json::put(&document, "service_deadline", true);
                if (!document.contains("deadline_writes"))
                    wire_json::put(&document, "deadline_writes", Json::array());
                append_rows(&document["deadline_writes"], &(*table)["deadline"]);
            }
            if (!table->contains("search_rank")) {
                if (!(*table)["tools"].empty())
                    ranked = false;
            } else if (rank.is_null())
                wire_json::replace(&rank, (*table)["search_rank"]);
            else {
                if (rank[1] != (*table)["search_rank"][1])
                    return "search policy mismatch";
                append_rows(&rank[2], &(*table)["search_rank"][2]);
            }
        }
        if (installation->extension && entry->first == installation->extension->id && !mounted)
            continue;
        for (auto row : (*table)["tools"]) {
            auto alias = row["alias"].get<std::string>();
            if (row.contains("consent") && row["consent"] != "none")
                wire_json::put(&document, "turn_destinations", true);
            if (!mounted) {
                if (generation == 1 && row["mode"] == "direct")
                    document["dormant"].push_back(
                        {{"alias", alias},
                         {"canonical", row["canonical"]},
                         {"description", row["description"]},
                         {"input_schema", row.contains("provider_schema") ? row["provider_schema"]
                                                                          : row["input_schema"]}});
                continue;
            }
            if (!owners.emplace(alias, entry->first).second)
                return "duplicate plugin alias: " + alias;
            if (!provider->entry.empty())
                document["idle_probes"][entry->first].push_back(alias);
            if (!provider->create && !row.contains("search_contract"))
                wire_json::put(
                    &row, "search_contract",
                    {{"input_contract", row["input_schema"]},
                     {"use_when", row["use_when"]},
                     {"do_not_use_when", row["do_not_use_when"]},
                     {"tags", row["tags"]},
                     {"execution",
                      {{"effect_kind", row["effect"]}, {"retry_policy", row["retry_policy"]}}}});
            if (row.contains("next_tool_hints") && row["next_tool_hints"].empty())
                row.erase("next_tool_hints");
            document["tools"].push_back(transfer::move(row));
        }
    }
    if (ranked && !rank.is_null()) {
        wire_json::put(&rank, std::size_t{0}, generation);
        wire_json::put(&document, "search_rank", transfer::move(rank));
    }
    auto parsed = parse_tool_facet_manifest(document.dump());
    if (std::holds_alternative<std::string>(parsed))
        return std::get<std::string>(transfer::move(parsed));
    auto result = std::get<DeclaredTools>(transfer::move(parsed));
    auto* catalogue = &result.manifest.catalog;
    catalogue->vocabulary.insert(installation->vocabulary.begin(), installation->vocabulary.end());
    auto* declared_tools = &document["tools"];
    for (auto t = declared_tools->cbegin(); t != declared_tools->cend(); ++t) {
        if (!t->contains("domain_aliases"))
            continue;
        auto* aliases = &(*t)["domain_aliases"];
        if (!text(&*t, "domain") || !aliases->is_array())
            return "invalid provider domain";
        auto* domain = (*t)["domain"].get_ptr<std::string const*>();
        for (auto key = aliases->begin(); key != aliases->end(); ++key) {
            if (!key->is_string())
                return "invalid provider domain alias";
            auto [it, fresh] = catalogue->domain_aliases.emplace(key->get<std::string>(), *domain);
            if (!fresh && it->second != *domain)
                return "conflicting plugin domain alias";
        }
    }
    // The separate host discovery transaction owns the new registrations.
    // Keep the startup authorization vector stable after validating their idle probes.
    std::erase_if(result.manifest.manageable,
                  [installation](std::string id) { return installation->discovered.contains(id); });
    Snapshot snapshot{{}, transfer::move(members), {}};
    // Settle producers before the scheduler that observes their writes.
    // Only members of this publication participate. A missing peer disarms
    // that service's work without suppressing independent review alarms.
    while (!timers.empty()) {
        auto front =
            read_range::first(timers.begin(), timers.end(), [timers = &timers](auto const* item) {
                return !read_range::any(timers->begin(), timers->end(), [item](auto const* other) {
                    return other->second == item->first;
                });
            });
        if (front == timers.end())
            return "cyclic service deadlines";
        snapshot.deadlines.push_back(front->first);
        timers.erase(front);
    }
    for (auto owner = owners.begin(); owner != owners.end(); ++owner) {
        auto rule = result.rules.find(owner->first);
        if (rule == result.rules.end())
            return "missing plugin authorization";
        snapshot.routes.emplace(
            owner->first, Route{std::exchange(owner->second, {}), std::exchange(rule->second, {})});
    }
    return Publication{transfer::move(result).manifest, transfer::move(snapshot)};
}
}
