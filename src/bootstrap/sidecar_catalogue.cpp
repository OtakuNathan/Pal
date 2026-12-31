#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "pal_native/read_range.hpp"
#include "pal_native/stdio_line.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sidecar_catalogue.hpp"
#include "../control/command_lexer.hpp"
#include "event_wire.hpp"
#include "installed_plugin_registry.hpp"
#include "../channel/configured_local_endpoint.hpp"
#include "../plugins/device_declaration.hpp"
#include "../plugins/workflow_image.hpp"
#include <lease/lease.hpp>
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
  if(field == object->end() || !field->is_string()) return false;
  auto const* name = &field->get_ref<std::string const&>();
  return name->size() <= limit && name->find('\0') == std::string::npos && name->find_first_not_of(" \t\r\n") != std::string::npos;
}
bool text(Json const* object, std::string_view key) noexcept { return text(object, key, 16384); }

bool one_of(Json const* object, std::string_view key, std::initializer_list<std::string_view> allowed) noexcept {
  auto it = object->find(key);
  return it != object->end() && it->is_string() && std::ranges::find(allowed, it->get_ref<std::string const&>()) != allowed.end();
}
bool valid_id(std::string_view name) noexcept {
  return !name.empty() && name.size() <= 96 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == name.npos;
}
bool valid_tool(Json const* tool, bool trusted) noexcept {
  if(!scheduling_valid(tool)) return false;
  for(auto key : {"alias", "canonical", "description", "use_when", "do_not_use_when", "summary", "domain", "module_id", "namespace"})
    if(!text(tool, key)) return false;
  if(!tool->contains("family") || !(*tool)["family"].is_string()) return false;
  if(!trusted && (tool->contains("isolated_transform") || !tool->contains("context_purpose") || (*tool)["context_purpose"] == "prompt_context")) return false;
  if(!valid_id((*tool)["alias"].get_ref<std::string const&>()) || !one_of(tool, "mode", {"direct", "indirect"}) ||
     (!trusted && (*tool)["mode"] != "indirect") || !one_of(tool, "consent", {"none", "required", "on_request"}) ||
     !one_of(tool, "effect", {"none", "local_read", "local_write", "external_read", "external_write", "control"}) ||
     !one_of(tool, "retry_policy", {"automatic", "reconcile_first", "never_automatic"}) ||
     !one_of(tool, "context_purpose", {"tool_output", "prompt_context"}) || !tool->contains("requires_approval") ||
     !(*tool)["requires_approval"].is_boolean() || !tool->contains("input_schema") || !one_of(&(*tool)["input_schema"], "type", {"object"}))
    return false;
  for(auto key : {"tags", "next_tool_hints", "examples"})
    if(!tool->contains(key) || !(*tool)[key].is_array()) return false;
  auto* tags = &(*tool)["tags"];
  if(!read_range::all(tags->begin(), tags->end(), [](Json const* tag) { return tag->is_string(); })) return false;
  if(auto aliases = tool->find("domain_aliases"); aliases != tool->end()) {
    if(!aliases->is_array() || aliases->size() > 8) return false;
    for(auto word = (*aliases).cbegin(); word != (*aliases).cend(); ++word) {
      if(!word->is_string()) return false;
      auto const* key = &word->get_ref<std::string const&>();
      if(key->empty() || key->size() > 320 || key->front() == ' ' || key->back() == ' ' || key->find("  ") != key->npos ||
         key->find_first_of("_-ABCDEFGHIJKLMNOPQRSTUVWXYZ") != key->npos || std::ranges::any_of(*key, [](unsigned char ch) { return ch < 32 || ch == 127; }))
        return false;
    }
  }
  if(auto policy = tool->find("isolated_transform"); policy != tool->end()) {
    if((*tool)["mode"] != "indirect" || !policy->is_object() || policy->size() != 2 || !policy->contains("output_tokens") ||
       !(*policy)["output_tokens"].is_number_unsigned() || !policy->contains("temperature") || !(*policy)["temperature"].is_number())
      return false;
  }
  for(auto key : {"resident_management", "resident_recall", "resident_mutation", "inspect_registry"})
    if(tool->contains(key)) return false;
  return true;
}
bool compatible_tools(Json const* row) {
  auto version = row->find("tool_result_api");
  return ((*row)["tools"].empty() && !row->contains("projection")) || (version != row->end() && version->is_number_unsigned() && *version == 3);
}
bool authorized(Json const* row, std::string_view id, bool trusted) noexcept {
  if(!row->is_object() || !row->contains("protocol") || (*row)["protocol"] != protocol || !row->contains("provider") || (*row)["provider"] != id ||
     !row->contains("tools") || !(*row)["tools"].is_array() || (*row)["tools"].size() > 256)
    return false;
  for(auto [field, value] : row->items()) {
    if(field == "tool_result_api" && value.is_number_unsigned()) continue;
    if(field == "tools" || field == "protocol" || field == "provider") continue;
    if(field == "post_events") {
      auto wire = event_wire(row);
      if(wire != EventWire::origin && !(trusted && trusted_notice(wire))) return false;
      continue;
    }
    if(field == "continuous" || field == "observations" || field == "projection" || field == "artifacts") {
      if(value != true) return false;
    } else if(field == "search_rank") {
      if(!value.is_array() || value.size() != 3 || !value[2].is_array()) return false;
    } else if(field == "provides" || field == "consumes") {
      if(!value.is_array() || value.size() > 32) return false;
      std::set<std::string> services;
      for(auto name = value.cbegin(); name != value.cend(); ++name) {
        if(!name->is_string()) return false;
        auto const* key = &name->get_ref<std::string const&>();
        if(key->empty() || key->size() > 96 || key->find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") != key->npos || !services.insert(*key).second)
          return false;
      }
    } else if(field == "deadline_peer" && trusted) {
      if(!row->contains("deadline") || !text(row, field, 96) || !row->contains("consumes") || !(*row)["consumes"].is_array() ||
         std::ranges::find((*row)["consumes"], value) == (*row)["consumes"].end())
        return false;
    } else if(field == "replaces" && trusted) {
      if(!value.is_object() || value.size() != 2 || !value.contains("group") || value["group"] != "execution.v1" || !text(&value, "surface", 256) ||
         !row->contains("post_events") || (*row)["post_events"] != "origin.v1")
        return false;
    } else if(field == "controls") {
      if(!value.is_object() || !value.contains("owner") || value["owner"] != id) return false;
    } else if(trusted && (field == "developer_guides" || field == "deadline" || field == "turn_destinations")) {
      if(!value.is_array()) return false;
    } else return false;
  }
  auto* tools = &(*row)["tools"];
  return read_range::all(tools->begin(), tools->end(), [trusted](auto const* tool) { return valid_tool(tool, trusted); });
}
bool declares(Json const* contract, std::string key, std::string const* service) {
  auto values = contract->find(key);
  return values != contract->end() && read_range::any(values->cbegin(), values->cend(), [service](auto const* name) { return *name == *service; });
}
bool admits_links(Installation const* state, std::string const* id, Json const* contract) {
  for(auto link = state->links.cbegin(); link != state->links.cend(); ++link)
    if((link->consumer == *id && !declares(contract, "consumes", &link->service)) || (link->provider == *id && !declares(contract, "provides", &link->service)))
      return false;
  return true;
}
std::string management_entry(bool third, std::string const* id) { return (third ? "pal.community." : "pal.plugins_builtin.") + *id + ".native_tools"; }
struct RejectedDescriptor {
  std::string reason;
};
struct LaunchPaths {
  std::string root, site, python;
  Plan prepare(ToolServiceProviders::Candidate installed, Json settings, bool physical) const {
    auto result = inspect(transfer::move(installed), transfer::move(settings), physical);
    if(auto* failed = std::get_if<RejectedDescriptor>(&result)) return std::exchange(failed->reason, {});
    if(auto* error = std::get_if<std::string>(&result)) return std::exchange(*error, {});
    return std::get<Provider>(transfer::move(result));
  }
  std::variant<Provider, std::string, RejectedDescriptor> inspect(ToolServiceProviders::Candidate installed, Json settings, bool physical) const {
    auto const* id = &installed.id;
    auto third = installed.community_observer || installed.execution_extension;
    auto directory = physical ? root + "/channel/providers/" + *id : third ? root + "/plugins/community/" + *id : site + "/pal/plugins_builtin/" + *id;
    if(!launch::canonical_source(directory)) return "invalid plugin code root: " + *id;
    auto desc = read_object(directory + "/sidecar.json");
    // Record only the shape of a retired descriptor so its group can stay
    // reserved. It has no launch authority, including during a hot recheck.
    const bool obsolete = desc && (desc->contains("tasks") || desc->contains("tool_observations") || desc->contains("execution_surface"));
    if(obsolete) {
      if(physical || desc->contains("post_events") || desc->contains("replaces") || desc->contains("tasks") == desc->contains("tool_observations") ||
         installed.execution_extension != desc->contains("execution_surface"))
        return RejectedDescriptor{"invalid retired device contract: " + *id};
      const auto field = desc->contains("tasks") ? "tasks" : "tool_observations";
      if((*desc)[field] != true) return RejectedDescriptor{"invalid retired event declaration: " + *id};
      wire_json::put(&*desc, "post_events", desc->contains("tasks") ? "notice.v1" : "origin.v1");
      desc->erase(field);
      if(installed.execution_extension) {
        wire_json::put(&*desc, "replaces", Json{{"group", "execution.v1"}, {"surface", (*desc)["execution_surface"]}});
        desc->erase("execution_surface");
      }
    }
    if(!desc || !authorized(&*desc, *id, !physical && (!third || installed.execution_extension)))
      return RejectedDescriptor{"missing or invalid pal.sidecar.v1 declaration: " + *id};
    if(desc->contains("controls") && !installed.controls) return "command contribution not granted: " + *id;
    if(third && desc->contains("post_events") && (*desc)["post_events"] != "origin.v1") return "unauthorized device event scope";
    if(installed.execution_extension != desc->contains("replaces")) return "missing or unexpected tool group declaration";
    if(!settings.is_object()) return "invalid host grant: " + *id;
    if(physical) {
      auto permit = settings.find("tools");
      if(permit != settings.end() && !permit->is_boolean()) return "invalid channel tool grant: " + *id;
      bool offers = !(*desc)["tools"].empty();
      if(!desc->contains("continuous") || desc->contains("projection") || desc->contains("post_events") ||
         offers != (permit != settings.end() && permit->get<bool>()) || (offers && !compatible_tools(&*desc)))
        return "invalid channel interface grant: " + *id;
      settings.erase("tools");
    }
    bool workflow_memory = false, scheduled_archive = false;
    bool workflows = !physical && !third && desc->contains("provides") &&
                     std::ranges::find((*desc)["provides"], Json("workflows.background.v1")) != (*desc)["provides"].end();
    if(installed.workflow_store != workflows) return "workflow service grant mismatch: " + *id;
    if(workflows != (event_wire(&*desc) == EventWire::workflow))
      return "workflow event contract mismatch: notice.v2 requires the workflow service and vice versa: " + *id;
    if(installed.maintenance_store && (third || physical || !desc->contains("controls") || !desc->contains("deadline")))
      return "missing maintenance controls: " + *id;
    if(workflows) {
      for(auto key : {"workflow_memory", "scheduled_archive"}) {
        auto field = settings.find(key);
        if(field == settings.end()) continue;
        if(!field->is_boolean()) return "invalid task data grant: " + *id;
        (std::string_view(key) == "workflow_memory" ? workflow_memory : scheduled_archive) = field->get<bool>();
        settings.erase(field);
      }
    }
    std::string entry;
    if(auto field = settings.find("entry"); field != settings.end()) {
      if(!field->is_string()) return "invalid plugin entry";
      entry.assign(field->get<std::string>());
      if(!entry.ends_with(".py") || !valid_id(entry.substr(0, entry.size() - 3))) return "invalid plugin entry";
      settings.erase(field);
    }
    std::map<std::string, std::string> deferred;
    if(auto field = settings.find("on_request"); field != settings.end()) {
      if(!field->is_object() || !desc->contains("consumes")) return "missing service declaration: " + *id;
      for(auto [service, target] : field->items()) {
        auto name = target.is_string() ? target.get<std::string>() : std::string{};
        if(!valid_id(name.starts_with("channel.") ? name.substr(8) : name) || target == *id ||
           std::ranges::find((*desc)["consumes"], Json(service)) == (*desc)["consumes"].end())
          return "invalid service binding: " + *id;
        deferred.emplace(service, target.get<std::string>());
      }
      settings.erase(field);
    }
    bool native = false;
    if(auto field = settings.find("launcher"); field != settings.end()) {
      if(*field != "native" && *field != "python") return "unsupported plugin launcher: " + *id;
      native = *field == "native";
      settings.erase(field);
    }
    bool continuous = desc->contains("continuous") || desc->contains("observations") || desc->contains("post_events") || desc->contains("deadline");
    std::string path = "/usr/bin:/bin";
    if(auto dirs = settings.find("executable_directories"); dirs != settings.end()) {
      if(!dirs->is_array() || dirs->size() > 16) return "invalid executable directory list";
      for(auto entry = (*dirs).cbegin(); entry != (*dirs).cend(); ++entry) {
        if(!entry->is_string()) return "invalid executable directory";
        auto value = entry->get<std::string>();
        struct stat s{};
        if(!launch::canonical_source(value) || value.find(':') != value.npos || ::lstat(value.c_str(), &s) || !S_ISDIR(s.st_mode) || s.st_mode & 0022)
          return "untrusted executable directory";
        path += ":" + value;
      }
      settings.erase(dirs);
    }
    bool network = false;
    if(auto grant = settings.find("network"); grant != settings.end()) {
      if(!grant->is_boolean()) return "invalid plugin network grant";
      network = grant->get<bool>();
      settings.erase(grant);
    }
    auto configured = launch::configure(settings, continuous);
    if(!std::holds_alternative<launch::Policy>(configured)) return "invalid plugin process policy: " + *id;
    auto policy = std::get<launch::Policy>(configured);
    auto sandbox = policy.sandbox == launch::Sandbox::platform;
    launch::Grants grants;
    grants.network = network;
    auto private_folder = [](std::string path) noexcept {
      if(::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return false;
      struct stat s{};
      return launch::canonical_source(path) && !::lstat(path.c_str(), &s) && S_ISDIR(s.st_mode) && s.st_uid == ::geteuid() && (s.st_mode & 0077) == 0;
    };
    auto store = root + "/sidecars/" + (physical ? "channel." : "") + *id;
    if(!private_folder(root + "/sidecars") || !private_folder(store)) return "unsafe private data directory: " + *id;
    if(sandbox) {
      grants.mounts.push_back({directory, "/pal/plugin"});
      grants.mounts.push_back({store, "/pal/state", true});
    }
    if(!entry.empty() && native) return "incompatible plugin entry";
    std::string script = !entry.empty() ? "/" + entry : native ? "/sidecar" : physical ? "/channel_host.py" : "/sidecar.py";
    struct stat executable{};
    if(!launch::canonical_source(directory + script) || ::lstat((directory + script).c_str(), &executable) || !S_ISREG(executable.st_mode) ||
       ::access((directory + script).c_str(), native ? X_OK : R_OK))
      return "invalid plugin executable: " + *id;
    auto target = (sandbox ? std::string("/pal/plugin") : directory) + script;
    plugin_child::Launch cmd;
    cmd.session_leader = true;
    if(sandbox && path != "/usr/bin:/bin") return "external executable directory outside sandbox";
    if(!sandbox) cmd.environment.assign({"PATH=" + path, "HOME=" + store, "PAL_PLUGIN_STATE=" + store, "LC_ALL=C.UTF-8"});
    // Only the admitted task owner gets the durable result exchange. It
    // cannot read the rest of the resident's data directory through this mount.
    if(!physical && !third && desc->contains("provides") &&
       std::ranges::find((*desc)["provides"], Json("workflows.background.v1")) != (*desc)["provides"].end()) {
      auto inbox = root + "/sidecars/.inbox";
      if(!private_folder(inbox)) return "background receipt directory unavailable";
      struct stat previous{};
      if(!::lstat((root + "/data/background-inbox.sqlite3").c_str(), &previous) || errno != ENOENT) return "legacy background inbox requires offline migration";
      if(sandbox) grants.mounts.push_back({inbox, "/pal/inbox", true});
      else cmd.environment.push_back("PAL_BACKGROUND_INBOX=" + inbox);
      if(scheduled_archive) {
        auto data = root + "/data";
        auto archive = data + "/conversation-history";
        auto layout = persistence::archive_outbox::prepare_daily_reader(root);
        if(layout.code != persistence::archive_outbox::Code::ok)
          return "conversation archive layout unavailable (code " + std::to_string(static_cast<int>(layout.code)) + ", system " +
                 std::to_string(layout.system) + ")";
        if(!launch::canonical_source(archive) || ::access(archive.c_str(), R_OK | X_OK)) return "conversation archive unavailable";
        if(sandbox) grants.mounts.push_back({archive, "/pal/archive"});
        else cmd.environment.push_back("PAL_SCHEDULED_ARCHIVE=" + archive);
      }
    }
    // Dreaming maintains the store. The task owner needs the catalogue for
    // generation pins only when explicitly enabled. Neither gets pal.sqlite3.
    if(installed.maintenance_store || workflow_memory) {
      auto storage = root + "/memory";
      if(!launch::canonical_source(storage)) return "memory workspace unavailable";
      if(sandbox) grants.mounts.push_back({storage, "/pal/memory", true});
      else cmd.environment.push_back("PAL_MEMORY_STORE=" + storage);
    }
    if(sandbox && launch::container_platform) {
      grants.interpreter.assign(python);
      grants.relay.assign(site + "/pal/plugins/docker_relay.py");
      if(!launch::canonical_source(grants.relay)) return "Docker relay unavailable";
    }
    // Pin the host SDK first. Imports owned by the attachment must then
    // precede stale wheels of the same name in the interpreter's site.
    static constexpr char python_entry[] = "import sys,runpy,os;lib,*sites,script=sys.argv[1:];sys.argv=[script];"
                                           "os.set_inheritable(3,False);os.set_inheritable(4,False);"
                                           "sys.path[:0]=[lib,*sites];import pal;sys.path.insert(1,os.path.dirname(script));"
                                           "os.chdir(os.environ['PAL_PLUGIN_STATE']);runpy.run_path(script,run_name='__main__')";
    if(native) cmd.image.assign(transfer::move(target));
    else if(sandbox && launch::container_platform) {
      cmd.image.assign("/opt/pal/bin/python");
      cmd.arguments.assign({"-I", "-B", "-c", python_entry, "/opt/pal/lib/pal-native", transfer::move(target)});
    } else {
      auto prefix = fs::path(python).parent_path().parent_path().string();
      if(!launch::canonical_source(prefix) || !launch::canonical_source(site)) return "untrusted plugin runtime root";
      auto lib = prefix + "/lib/pal-native";
      if(sandbox) {
        grants.mounts.push_back({prefix, "/pal/runtime"});
        if(!site.starts_with(prefix + "/")) grants.mounts.push_back({site, "/pal/site"});
      }
      auto mapped = sandbox ? "/pal/runtime" + python.substr(prefix.size()) : python;
      auto sdk = sandbox ? (site.starts_with(prefix + "/") ? "/pal/runtime" + site.substr(prefix.size()) : "/pal/site") : site;
      cmd.image.assign(transfer::move(mapped));
      cmd.arguments.assign({"-I", "-B", "-c", python_entry, sandbox ? "/pal/runtime/lib/pal-native" : lib, transfer::move(sdk), transfer::move(target)});
    }
    Declaration spec{*id, *transfer::move(desc), transfer::move(cmd), policy, transfer::move(grants)};
    spec.on_request.merge(deferred);
    // Only this installed owner has the Manager's 600 s durable drain.
    // Upgrade the deadline after the transport confirms Shutdown.
    if(workflows) spec.shutdown_timeout = 605000;
    return Provider{
        transfer::move(spec), management_entry(third, id), std::exchange(installed.dependencies, {}), !third, installed.enabled, {}, {}, false, obsolete};
  }
};
}
static std::optional<std::string> read_resource(std::string path) noexcept {
  persistence::Descriptor file(::pal::native_v1::posix::open_file(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  struct stat meta{};
  if(!file.valid() || ::fstat(file.get(), &meta) || !S_ISREG(meta.st_mode) || meta.st_size <= 0 || static_cast<std::uint64_t>(meta.st_size) > bound) return {};
  std::string raw(static_cast<size_t>(meta.st_size), '\0');
  for(size_t offset = 0; offset < raw.size();) {
    auto count = ::read(file.get(), raw.data() + offset, raw.size() - offset);
    if(count < 0 && errno == EINTR) continue;
    if(count <= 0) return {};
    offset += static_cast<size_t>(count);
  }
  char extra;
  if(::read(file.get(), &extra, 1) != 0 || file.close()) return {};
  return raw;
}
std::optional<Json> read_object(std::string path) noexcept {
  auto bytes = read_resource(transfer::move(path));
  if(!bytes || !std::holds_alternative<ir::JsonObjectMembers>(ir::split_json_object_strict(*bytes))) return {};
  auto* raw = &*bytes;
  auto object = ir::parse_json(*raw);
  if(auto* json = std::get_if<Json>(&object); json && json->is_object()) return std::get<Json>(transfer::move(object));
  return {};
}
std::variant<Declaration, std::string> channel_launch(std::string root, LanguageRuntimeOptions runtime, std::string id, std::string version) noexcept {
  if(id.empty() || id.size() > 128 || !std::isalnum(static_cast<unsigned char>(id.front())) ||
     id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != id.npos)
    return "invalid channel owner";
  auto site = read_range::first(runtime.search_paths.begin(), runtime.search_paths.end(),
                                [](auto const* path) { return ::access((*path + "/pal/__init__.py").c_str(), F_OK) == 0; });
  if(site == runtime.search_paths.end()) return "no installed channel SDK";
  auto path = root + "/config/native_tool_providers.json";
  auto settings = Json::object();
  if(::access(path.c_str(), F_OK) == 0) {
    auto config = read_object(path);
    if(!config) return "channel grant unavailable";
    if(config->contains("channels")) {
      auto* channels = &(*config)["channels"];
      if(!channels->is_object()) return "invalid channel grant";
      if(channels->contains(id)) wire_json::replace(&settings, (*channels)[id]);
    }
  }
  ToolServiceProviders::Candidate channel{transfer::move(id), transfer::move(version)};
  auto item = LaunchPaths{transfer::move(root), *site, runtime.python_executable}.prepare(transfer::move(channel), transfer::move(settings), true);
  if(std::holds_alternative<std::string>(item)) return std::get<std::string>(transfer::move(item));
  return std::get<Provider>(transfer::move(item)).spec;
}
// Keep only the last host-approved owner. A receipt cannot grant a process,
// but can withhold the basic aliases when the package can no longer identify
// itself. Only an existing host grant can exercise this reservation.
static bool remember_owner(std::string root, std::string id) noexcept {
  auto path = root + "/config/.execution-owner";
  if(auto current = read_resource(path); current && *current == id) return true;
  auto pending = path + ".pending";
  if(::unlink(pending.c_str()) && errno != ENOENT) return false;
  persistence::Descriptor file(posix::open_file(pending.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if(!file.valid() || !persistence::write_text(file.get(), id, 0) || ::fsync(file.get()) || file.close() || ::rename(pending.c_str(), path.c_str()))
    return false;
  persistence::Descriptor folder(posix::open_file((root + "/config").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  return folder.valid() && !::fsync(folder.get()) && !folder.close();
}
static bool bind_group(Installation const* state, std::string id, Provider* candidate) noexcept {
  if(!state->grants.contains("execution")) return false;
  auto host = read_resource(state->site + "/pal/execution/native_direct.json");
  auto resource = candidate->spec.contract["replaces"]["surface"].get<std::string>();
  auto slash = resource.find('/');
  if(!host || slash == resource.npos || !valid_id(resource.substr(0, slash)) || resource.substr(slash) != "/native_direct.json") return false;
  auto file = state->root + "/plugins/community/" + id + "/" + resource;
  if(!launch::canonical_source(file)) return false;
  auto offered = read_resource(file);
  if(!offered) return false;
  auto direct = Json::parse(*host, nullptr, false);
  auto incoming = Json::parse(*offered, nullptr, false);
  if(!direct.is_array() || direct.empty() || incoming != direct) return false;
  auto const* tools = &candidate->spec.contract["tools"];
  std::size_t count = 0;
  for(auto it = tools->cbegin(); it != tools->cend(); ++it) {
    if((*it)["mode"] != "direct") continue;
    ++count;
    auto name = read_range::first(direct.cbegin(), direct.cend(), [alias = &(*it)["alias"]](Json const* item) {
      return item->is_object() && item->contains("alias") && (*item)["alias"] == *alias;
    });
    if(name == direct.cend() || !name->contains("input_schema") || !name->contains("description") || !name->contains("canonical") ||
       (*it)["canonical"] != (*name)["canonical"] || (*it)["description"] != (*name)["description"] ||
       (*it)[it->contains("provider_schema") ? "provider_schema" : "input_schema"] != (*name)["input_schema"])
      return false;
  }
  if(count != direct.size()) return false;
  candidate->replacement.emplace("execution", *transfer::move(host), transfer::move(file), execution_delegates());
  return true;
}
Plan recheck(Installation const* state, ToolServiceProviders::Candidate const* owner, bool discovered) noexcept {
  auto const* id = &owner->id;
  if(!valid_id(*id)) return "invalid service id";
  if(state->withheld == *id && !owner->execution_extension) return "reserved execution owner requires its original interface: " + *id;
  auto config = read_object(state->root + "/config/native_tool_providers.json");
  if(!config || !config->contains("protocol") || (*config)["protocol"] != protocol || !config->contains("providers") || !(*config)["providers"].is_object() ||
     !(*config)["providers"].contains(*id))
    return "missing plugin grant: " + *id;
  std::string verified;
  if(owner->installed_manifest || discovered) {
    namespace p = config::plugins;
    auto registry = observe_installed_plugin_registry(state->root);
    auto* roster = std::get_if<p::Roster>(&registry);
    if(!roster) return "plugin inventory unavailable: " + *id;
    auto row = std::ranges::find(roster->rows, *id, &p::RosterRow::identity);
    if(row == roster->rows.end() || row->removal_pending) return "missing, invalid or ambiguous plugin.toml: " + *id;
    auto const* facts = &row->manifest;
    verified.assign(facts->version);
    auto kind = plugins::device_service(lease::access::make_ro(*facts));
    using enum plugins::DeviceService;
    auto expected = owner->community_observer    ? observer
                    : owner->execution_extension ? replacement
                    : owner->workflow_store      ? workflow
                    : owner->maintenance_store   ? maintenance
                                                 : ordinary;
    if(kind != expected || (owner->unidentified && !row->enabled) || (!owner->unidentified && facts->version != owner->version) ||
       (expected != maintenance && facts->requires_plugins != owner->dependencies) ||
       (expected == ordinary && owner->controls != !facts->requires_ports.empty()))
      return "plugin identity, enablement or topology changed; re-enumerate before attachment: " + *id;
  }
  if(discovered) {
    auto manifest = config::packages::distribution_manifest({state->site + "/pal/plugins_builtin"}, *id);
    auto* row = std::get_if<config::packages::BuiltinManifest>(&manifest);
    if(!row || row->version != owner->version) return "installed service version mismatch: " + *id;
  }
  auto candidate = LaunchPaths{state->root, state->site, state->runtime.python_executable}.prepare(*owner, (*config)["providers"][*id], false);
  if(*id == state->role_provider && state->model_access && std::holds_alternative<Provider>(candidate)) {
    auto* spec = &std::get<Provider>(candidate).spec;
    auto models = state->root + "/sidecars/.models";
    if(spec->policy.sandbox == launch::Sandbox::platform) spec->grants.mounts.push_back({models, "/pal/models"});
    else spec->command.environment.push_back("PAL_TASK_MODELS=" + models);
  }
  if(auto* p = std::get_if<Provider>(&candidate)) {
    p->verified_version.assign(transfer::move(verified));
    if(p->obsolete) return "obsolete pull event contract, upgrade plugin before attachment: " + *id;
    auto current = state->grants.find(*id);
    if(owner->execution_extension && !bind_group(state, *id, p)) return "Execution provider contract mismatch: " + *id;
    auto const* contract = &p->spec.contract;
    if(!compatible_tools(contract)) return "plugin " + *id + " requires tool_result_api 3";
    if(!admits_links(state, id, contract)) return "unauthorized peer binding: " + *id;
    if(!state->refused.contains(*id))
      for(auto const* name : {"post_events", "replaces", "consumes", "provides", "projection"}) {
        auto previous = current != state->grants.end() && current->second.spec.contract.contains(name);
        if(previous != contract->contains(name) || (previous && current->second.spec.contract[name] != (*contract)[name]))
          return "changed service topology: " + *id;
      }
    auto direct = [](Json const* declaration) {
      Json entries = Json::array();
      auto* tools = &(*declaration)["tools"];
      for(auto t = tools->begin(); t != tools->end(); ++t)
        if((*t)["mode"] == "direct")
          entries.push_back({(*t)["alias"], (*t)["canonical"], (*t)["description"], (*t)[t->contains("provider_schema") ? "provider_schema" : "input_schema"]});
      return entries;
    };
    if(!owner->execution_extension && (current == state->grants.end() ? Json::array() : direct(&current->second.spec.contract)) != direct(contract))
      return "cannot replace the frozen direct tool surface: " + *id;
  }
  return candidate;
}
std::variant<Declaration, std::string> tokenizer_launch(std::string root, LanguageRuntimeOptions runtime) noexcept {
  auto site = read_range::first(runtime.search_paths.begin(), runtime.search_paths.end(),
                                [](auto const* dir) { return ::access((*dir + "/pal/__init__.py").c_str(), F_OK) == 0; });
  if(site == runtime.search_paths.end()) return "missing installed tokenizer SDK";
  auto policy = Json::object();
  auto path = root + "/config/native_tool_providers.json";
  if(!::access(path.c_str(), F_OK)) {
    auto config = read_object(path);
    if(!config) return "unreadable tokenizer settings";
    if(config->contains("tokenizer")) wire_json::replace(&policy, (*config)["tokenizer"]);
  }
  ToolServiceProviders::Candidate tokenizer{"archive_terms", "1"};
  auto plan = LaunchPaths{transfer::move(root), *site, runtime.python_executable}.prepare(transfer::move(tokenizer), transfer::move(policy), false);
  if(std::holds_alternative<std::string>(plan)) return std::get<std::string>(transfer::move(plan));
  auto spec = std::get<Provider>(transfer::move(plan)).spec;
  if(spec.contract.size() != 3 || !spec.contract["tools"].empty()) return "tokenizer cannot declare unrelated capabilities";
  return spec;
}
ChannelRepair inspect_channel_repair(Installation* state, std::string id) noexcept {
  namespace p = config::plugins;
  if(state->grants.contains(id) || state->refused.contains(id)) return "Channel identity already in use";
  auto plugins = observe_installed_plugin_registry(state->root);
  auto const* roster = std::get_if<p::Roster>(&plugins);
  if(!roster) return "Plugin inventory unavailable. Inspect the runtime configuration.";
  p::Issues issues;
  auto physical = p::observe_channel_provider_roster(state->root, &issues);
  auto const* rows = std::get_if<p::RuntimeChannelRoster>(&physical);
  if(!rows) return "Channel inventory unavailable. Check the provider installation.";
  auto selected = std::ranges::find(*rows, id, &p::RuntimeChannelManifest::id);
  if(selected == rows->end() || selected->location != "channel/providers/" + id || !selected->enabled ||
     selected->native_module != "pal.channel.native_installed_provider" || selected->channel_types.empty())
    return "Check provider.toml in the listed location. The provider must be enabled, unique and match its installation.";
  std::vector<channel::ExternalChannelKind> kinds;
  ChannelAdmission result;
  for(auto it = rows->cbegin(); it != rows->cend(); ++it) {
    if(!it->enabled) continue;
    for(auto type = it->channel_types.cbegin(); type != it->channel_types.cend(); ++type) {
      kinds.push_back({*type, it->id, it->version, it->native_module});
      if(it->id == id) result.kinds.push_back(kinds.back());
    }
  }
  std::optional<channel::InstalledChannelRoster> installed;
  installed.emplace(lease::access::make_ro(*roster));
  auto config =
      channel::configured_local_endpoint(state->root, transfer::move(kinds), channel::ExternalProviderSource::declared_manifest, transfer::move(installed));
  if(!std::holds_alternative<channel::ConfiguredChannelPlan>(config))
    return "Channel binding conflict or unavailable inventory. Inspect the configured endpoints.";
  auto plan = std::get<channel::ConfiguredChannelPlan>(transfer::move(config));
  for(auto endpoint : transfer::Drain{std::exchange(plan.external, {})})
    if(endpoint.provider == id && endpoint.enabled) result.endpoints.push_back(transfer::move(endpoint));
  if(result.endpoints.empty()) return "No enabled provider registration. Check channel endpoint configuration and plugin enablement.";
  auto checked = channel_launch(state->root, state->runtime, id, selected->version);
  if(auto* failure = std::get_if<std::string>(&checked)) return std::exchange(*failure, {});
  auto spec = std::get<Declaration>(transfer::move(checked));
  result.composite = !spec.contract.at("tools").empty();
  auto pending = state->pending_channels.find(id);
  if(result.composite != (pending != state->pending_channels.end()) || !admits_links(state, &id, &spec.contract))
    return "Channel tool or service binding not granted. Inspect host grants.";
  // Hold a declaration only. No session, membership or tool route exists
  // before the Channel Hub admits this exact provider and opens its stream.
  if(result.composite) pending->second.emplace(Provider{transfer::move(spec), {}, {}, true, true, {}, {}, true});
  return result;
}
Inventory discover(std::string root, LanguageRuntimeOptions runtime, ToolFacetMount mount) noexcept {
  auto config = read_object(root + "/config/native_tool_providers.json");
  if(!config || !config->contains("protocol") || (*config)["protocol"] != protocol || !config->contains("providers") || !(*config)["providers"].is_object())
    return "requires host configuration pal.sidecar.v1; rebuild legacy tool packages before mounting";
  for(auto [key, value] : config->items())
    if(key != "protocol" && key != "providers" && key != "channels" && key != "links" && key != "management" && key != "execution" && key != "memory" &&
       key != "memory_writes" && key != "tokenizer" && key != "role" && key != "role_models" && key != "execution_owner")
      return "unknown host configuration field";
  std::string site;
  for(auto path = runtime.search_paths.cbegin(); path != runtime.search_paths.cend(); ++path)
    if(::access((*path + "/pal/__init__.py").c_str(), F_OK) == 0) {
      site.assign(*path);
      break;
    }
  if(site.empty()) return "no installed SDK";
  Installation result{.root = root,
                      .site = site,
                      .validate_routes = std::exchange(mount.validate_routes, {}),
                      .runtime = runtime,
                      .candidates = std::exchange(mount.services.candidates, {})};
  auto core = read_object(site + "/pal/execution/native_core.json");
  if(!core) return "missing host declaration table";
  if(!core->contains("domain_aliases") || !(*core)["domain_aliases"].is_object()) return "invalid host domain vocabulary";
  for(auto [alias, domain] : (*core)["domain_aliases"].items()) {
    if(alias.empty() || !domain.is_string() || domain.empty()) return "invalid host domain alias";
    result.vocabulary.emplace(alias, domain.get<std::string>());
  }
  if(config->contains("role")) {
    // The per-assignment image is fixed. No provider, path, transport,
    // environment variable name or resident administrative tool is selectable.
    auto const* capabilities = &(*config)["role"];
    if(config->size() != 3 || !(*config)["providers"].empty() || !capabilities->is_array() || capabilities->empty() || capabilities->size() > 3 ||
       !result.candidates.empty())
      return "invalid assignment roster";
    bool limited = capabilities->size() == 1 && capabilities->front() == "skill";
    std::set<std::string> seen;
    for(auto scope = (*capabilities).cbegin(); scope != (*capabilities).cend(); ++scope)
      if((*scope != "skill" && *scope != "workspace" && *scope != "workflow") || !seen.insert(scope->get<std::string>()).second)
        return "invalid assignment service";
    if(!limited && (!plugins::WorkflowImage::sandboxed() || !launch::canonical_source(root + "/role_pack.json")))
      return "assignment capabilities require a sandboxed role pack";
    plugin_child::Launch cmd;
    cmd.session_leader = true;
    cmd.image.assign(runtime.python_executable);
    cmd.environment.assign({"PAL_PLUGIN_STATE=" + root, "PAL_ROLE_SERVICES=" + capabilities->dump(), "LC_ALL=C.UTF-8"});
    if(!limited) {
      // The supervisor already selected the exact shielded files. Only the
      // fixed workspace service may use its private editor socket. Remap it
      // past Portal and peer control, never into an arbitrary plugin or tool.
      if(auto* inherited = std::getenv("PAL_BWRAP_COMPANION_FD"); inherited && seen.contains("workspace")) {
        std::string_view value(inherited);
        int fd = -1, type{};
        auto end = value.data() + value.size();
        auto number = std::from_chars(value.data(), end, fd);
        // getpeername may truncate the peer name. Only the family is required.
        sockaddr address{};
        socklen_t size = sizeof(address), bytes = sizeof(type);
        if(number.ec != std::errc{} || number.ptr != end || fd < 3 || ::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &bytes) || type != SOCK_SEQPACKET ||
           ::getpeername(fd, &address, &size) || size < offsetof(sockaddr, sa_data) || address.sa_family != AF_UNIX || !posix::close_on_exec(fd))
          return "invalid private assignment editor capability";
        cmd.assignment_fd = fd;
        cmd.environment.emplace_back("PAL_BWRAP_COMPANION_FD=5");
      }
      // The sandbox's read-only Git shim uses /usr/bin/python3 and the
      // installed msgpack package. Never forward the host's PYTHONPATH.
      cmd.environment.push_back("PYTHONPATH=" + site);
      cmd.environment.emplace_back("PAL_DATABASE_READ_ONLY=1");
      cmd.environment.emplace_back("PYTHONDONTWRITEBYTECODE=1");
      plugins::WorkflowImage::assignment_environment(lease::access::make_rw(cmd.environment));
    }
    auto lib = fs::path(runtime.python_executable).parent_path().parent_path().string() + "/lib/pal-native";
    if(::access((lib + "/_pal_sidecar.so").c_str(), R_OK))
      for(auto p = runtime.search_paths.cbegin(); p != runtime.search_paths.cend(); ++p)
        if(!::access((*p + "/_pal_sidecar.so").c_str(), R_OK)) {
          lib.assign(*p);
          break;
        }
    if(!launch::canonical_source(lib + "/_pal_sidecar.so") || !launch::canonical_source(plugins::WorkflowImage::assignment_source(site)))
      return "role adapter not installed";
    lease::access::make_rw(cmd.arguments).assign(plugins::WorkflowImage::assignment(transfer::move(lib), site));
    Declaration scoped{"role", Json{}, transfer::move(cmd), {launch::Residency::resident}, {}};
    scoped.scoped_manifest = [](Json const* live) {
      if(!authorized(live, "role", true) || !compatible_tools(live)) return false;
      for(auto [key, _] : live->items())
        if(key != "tool_result_api" && key != "tools" && key != "search_rank" && key != "protocol" && key != "provider" && key != "developer_guides")
          return false;
      return true;
    };
    result.grants.emplace("role", Provider{transfer::move(scoped), {}, {}, true, true});
    result.policies.emplace("role", execution_policies(ExecutionSurface::scoped));
    return result;
  }
  struct stat role{};
  if(!::lstat((root + "/role_pack.json").c_str(), &role) || errno != ENOENT) return "a role cannot open host tools";
  auto valid_host = [core = &*core](std::string name) {
    if(!core->contains(name)) return false;
    auto const* table = &(*core)[name];
    if(!table->contains("tools") || !(*table)["tools"].is_array() || !table->contains("search_rank") || !(*table)["search_rank"].is_array() ||
       (*table)["search_rank"].size() != 3 || !(*table)["search_rank"][2].is_array() || !table->contains("developer_guides") ||
       !(*table)["developer_guides"].is_array())
      return false;
    auto* tools = &(*table)["tools"];
    for(auto t = tools->begin(); t != tools->end(); ++t)
      if(!text(&*t, "alias") || !text(&*t, "canonical") || !text(&*t, "mode") || !text(&*t, "description") || !t->contains("input_schema")) return false;
    return true;
  };
  if(config->contains("management")) {
    if(!(*config)["management"].is_boolean()) return "invalid host management setting";
    if((*config)["management"] == true) {
      if(!valid_host("management")) return "missing host management contract";
      wire_json::replace(&result.host_tools, std::exchange((*core)["management"]["tools"], {}));
      wire_json::replace(&result.host_rank, std::exchange((*core)["management"]["search_rank"], {}));
    }
  }
  for(auto name : {"memory", "memory_writes"}) {
    if(!config->contains(name)) continue;
    auto* selected = &(*config)[name];
    if(!selected->is_boolean()) return "invalid memory tool selection";
    if(*selected == false) continue;
    std::error_code ec;
    auto role = fs::symlink_status(root + "/role_pack.json", ec);
    if(role.type() != fs::file_type::not_found || (ec && ec != std::errc::no_such_file_or_directory)) return "memory tools unavailable in roles";
    if(!valid_host(name)) return "missing host memory declaration";
    auto* table = &(*core)[name];
    auto* source_tools = &(*table)["tools"];
    for(auto tool = source_tools->begin(); tool != source_tools->end(); ++tool) result.host_tools.push_back(std::exchange(*tool, {}));
    auto* guides = &(*table)["developer_guides"];
    for(auto it = guides->begin(); it != guides->end(); ++it) {
      auto guide = std::exchange(*it, {});
      if(!text(&guide, "text")) return "invalid memory guide";
      auto* payload = &guide["text"].get_ref<std::string&>();
      constexpr std::string_view marker = "\"/__pal_runtime__/data/conversation-history\"";
      if(auto offset = payload->find(marker); offset != std::string::npos)
        payload->replace(offset, marker.size(), Json(root + "/data/conversation-history").dump());
      result.host_guides.push_back(transfer::move(guide));
    }
    auto* rank = &(*table)["search_rank"];
    if(result.host_rank.is_null()) wire_json::replace(&result.host_rank, std::exchange(*rank, {}));
    else {
      if((*rank)[1] != result.host_rank[1]) return "memory search policy mismatch";
      for(auto row = (*rank)[2].begin(); row != (*rank)[2].end(); ++row) result.host_rank[2].push_back(std::exchange(*row, {}));
    }
  }
  if(auto execution = config->find("execution"); execution != config->end()) {
    if(!execution->is_boolean()) return "invalid host execution setting";
    if(*execution == true) {
      if(!valid_host("execution")) return "missing host execution declarations";
      std::error_code ec;
      auto role = fs::symlink_status(root + "/role_pack.json", ec);
      if(role.type() != fs::file_type::not_found || (ec && ec != std::errc::no_such_file_or_directory)) return "requires scoped role execution";
      result.grants.emplace(
          "execution",
          Provider{{"execution", std::exchange((*core)["execution"], {}), {}, {launch::Residency::resident}, {}}, {}, {}, true, true, [root](Loop loop) {
                     return make_execution_service(transfer::move(loop), root);
                   }});
      result.policies.emplace("execution", execution_policies(ExecutionSurface::basic));
    }
  }
  LaunchPaths paths{root, site, runtime.python_executable};
  auto receipt = root + "/config/.execution-owner";
  auto pinned = read_resource(receipt);
  if(config->contains("execution_owner")) {
    if(!(*config)["execution_owner"].is_string()) return "invalid execution owner";
    pinned.emplace((*config)["execution_owner"].get<std::string>());
  } else if(!pinned && (::access(receipt.c_str(), F_OK) == 0 || errno != ENOENT)) return "unreadable execution owner receipt";
  if(pinned && !valid_id(*pinned)) return "invalid execution owner receipt";
  // Validate host policy once. An absent or damaged device cannot invalidate
  // another grant. Each endpoint proves its own half before publication.
  if(auto list = config->find("links"); list != config->end()) {
    if(!list->is_array() || list->size() > 128) return "invalid link grants";
    std::set<Grant::Key> unique;
    for(auto row = (*list).cbegin(); row != (*list).cend(); ++row) {
      if(!row->is_object() || row->size() != 3 || !text(&*row, "consumer", 96) || !text(&*row, "provider", 96) || !text(&*row, "service", 96))
        return "invalid plugin link";
      Grant link{(*row)["consumer"].get<std::string>(), (*row)["provider"].get<std::string>(), (*row)["service"].get<std::string>()};
      if(link.consumer == link.provider || !unique.insert(link.key()).second) return "unauthorized peer binding";
      for(auto const* id : {&link.consumer, &link.provider}) {
        if(!valid_id(*id) || result.grants.contains(*id) ||
           (!(*config)["providers"].contains(*id) && (!config->contains("channels") || !(*config)["channels"].contains(*id))))
          return "unauthorized peer binding";
      }
      result.links.push_back(transfer::move(link));
    }
  }
  std::string group_owner;
  for(auto [id, grant] : (*config)["providers"].items()) {

    if(!valid_id(id) || id == "execution") return "invalid or reserved provider identity";
    bool held = pinned && *pinned == id && result.grants.contains("execution");
    if(held && std::ranges::find(result.candidates, id, &ToolServiceProviders::Candidate::id) == result.candidates.end()) {
      result.candidates.push_back({.id = id, .version = {}, .execution_extension = true, .unidentified = true, .installed_manifest = true});
    }
    auto entry = std::ranges::find(result.candidates, id, &ToolServiceProviders::Candidate::id);
    if(held && entry->unidentified) {
      entry->community_observer = false;
      entry->execution_extension = true;
    }
    if(entry == result.candidates.end()) {
      stdio::line(stderr, {"plugin hub: no admitted declaration for ", id.c_str(), ", grant inactive"});
      continue;
    }
    if(entry->execution_extension || held) {
      if(!group_owner.empty()) return "ambiguous execution owner grants";
      group_owner.assign(id);
      auto host = read_resource(site + "/pal/execution/native_direct.json");
      if(!host || !result.grants.contains("execution")) return "missing tool group owner";
      result.frozen_surface.assign(*transfer::move(host));
      result.policies.emplace(id, execution_policies(ExecutionSurface::replacement));
    }
    auto refuse = [state = &result, key = &entry->id, group = entry->execution_extension || held,
                   third = entry->community_observer || entry->execution_extension](std::string reason) {
      if(group) state->withheld.assign(*key);
      state->refused.emplace(*key, management_entry(third, key));
      state->refusal_reasons.emplace(*key, reason);
      stdio::line(stderr, {"plugin hub: ", key->c_str(), ": ", reason.c_str(), ", left detached for repair"});
    };
    if(entry->unidentified || (held && !entry->execution_extension)) {
      refuse("invalid plugin.toml");
      continue;
    }
    if(id == "checklist" && !entry->community_observer && !entry->execution_extension) {
      if(!grant.is_object() || !grant.empty() || !valid_host(id) || !admits_links(&result, &entry->id, &(*core)[id]))
        return "invalid built-in checklist contract";
      result.grants.emplace(id, Provider{{id, std::exchange((*core)[id], {}), {}, {launch::Residency::resident}, {}},
                                         "pal.plugins_builtin." + id + ".native_tools",
                                         entry->dependencies,
                                         true,
                                         entry->enabled,
                                         [](Loop) { return make_checklist_service(); }});
      continue;
    }
    auto value = paths.prepare(*entry, grant, false);
    if(auto* failed = std::get_if<std::string>(&value)) {
      refuse(std::exchange(*failed, {}));
      continue;
    }
    auto candidate = std::get<Provider>(transfer::move(value));
    if(!compatible_tools(&candidate.spec.contract) && (entry->execution_extension || candidate.spec.contract.contains("post_events"))) {
      refuse("requires tool_result_api 3");
      continue;
    }
    if(!admits_links(&result, &entry->id, &candidate.spec.contract)) {
      refuse("unauthorized peer binding");
      continue;
    }
    if(entry->execution_extension && !bind_group(&result, id, &candidate)) {
      refuse("Execution provider contract mismatch");
      continue;
    }
    if(entry->workflow_store) result.role_provider.assign(id);
    result.grants.emplace(id, transfer::move(candidate));
  }
  // A channel contributes a catalogue only under a second, explicit host grant.
  // Its existing physical owner retains sole custody of the process and streams.
  if(auto channels = config->find("channels"); channels != config->end()) {
    if(!channels->is_object()) return "invalid channel grants";
    for(auto row = channels->cbegin(); row != channels->cend(); ++row) {
      if(!row->contains("tools") || (*row)["tools"] != true) continue;
      auto it = mount.channels.find(row.key());
      if(it == mount.channels.end() || !it->second.load_error.empty()) {
        result.pending_channels.try_emplace(row.key());
        continue;
      }
      if(it->second.origin != ChannelOrigin::external || result.grants.contains(it->first) || result.refused.contains(it->first))
        return "occupied composite identity";
      auto value = paths.prepare({it->first, it->second.version, it->second.enabled}, *row, true);
      if(auto* error = std::get_if<std::string>(&value)) {
        stdio::line(stderr, {"channel tool catalogue refused: ", error->c_str()});
        continue;
      }
      auto p = std::get<Provider>(transfer::move(value));
      if(!admits_links(&result, &it->first, &p.spec.contract)) {
        stdio::line(stderr, {"channel tool catalogue refused: unauthorized peer binding: ", it->first.c_str()});
        continue;
      }
      p.entry.clear();
      p.physical = true;
      result.grants.emplace(it->first, transfer::move(p));
    }
  }
  if(config->contains("role_models") && !result.role_provider.empty()) {
    auto selection = (*config)["role_models"];
    if(!model_rows(root, selection)) return "role model selection unavailable";
    auto models = root + "/sidecars/.models";
    struct stat dir{};
    if((::mkdir(models.c_str(), 0700) && errno != EEXIST) || !launch::canonical_source(models) || ::lstat(models.c_str(), &dir) || !S_ISDIR(dir.st_mode) ||
       dir.st_uid != ::geteuid() || (dir.st_mode & 0077))
      return "unsafe role catalogue directory";
    auto* task = &result.grants.at(result.role_provider).spec;
    if(task->policy.sandbox == launch::Sandbox::platform) task->grants.mounts.push_back({models, "/pal/models"});
    else task->command.environment.push_back("PAL_TASK_MODELS=" + models);
    auto lib = fs::path(runtime.python_executable).parent_path().parent_path().string() + "/lib/pal-native";
    plugin_child::Launch cmd;
    cmd.image.assign(runtime.python_executable);
    cmd.session_leader = true;
    cmd.environment.assign({"PATH=/usr/bin:/bin", "HOME=" + models, "PAL_PLUGIN_STATE=" + models, "LC_ALL=C.UTF-8"});
    lease::access::make_rw(cmd.arguments).assign(plugins::WorkflowImage::model_access(transfer::move(lib), site));
    Json contract = {{"protocol", protocol}, {"provider", "model_access"}, {"tools", Json::array()}};
    auto setup = [selection = transfer::move(selection), root]() -> std::optional<std::string> {
      auto rows = model_rows(root, selection);
      if(!rows) return {};
      auto request = *transfer::move(rows);
      wire_json::put(&request, "secret_file", root + "/secrets.json");
      auto* records = &request["rows"];
      for(auto row = records->begin(); row != records->end(); ++row) {
        auto const* ref = &(*row)["credential_ref"];
        if(std::ranges::find(request["environment"], *ref) != request["environment"].end()) {
          auto* value = std::getenv(ref->get_ref<std::string const&>().c_str());
          if(!value || !*value || !utf8::valid_utf8(value)) return {};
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
  if(!group_owner.empty() && result.withheld.empty() && !remember_owner(root, group_owner)) return "cannot preserve execution owner receipt";
  return result;
}
bool valid_view(Json const* view, std::string_view id) noexcept {
  return view->size() == 4 + view->contains("tool_result_api") && view->contains("search_rank") && authorized(view, id, false) && compatible_tools(view);
}
// The copied provider contract owns the array. Compact it in order,
// moving only surviving rows after the first removal.
template <class Removed> static void remove_rows(Json* rows, Removed remove) {
  auto first = rows->begin();
  for(auto it = rows->begin(); it != rows->end(); ++it) {
    if(remove(&*it)) continue;
    if(first != it) wire_json::replace(&*first, std::exchange(*it, {}));
    ++first;
  }
  if(first != rows->end()) rows->erase(first, rows->end());
}
static void append_rows(Json* target, Json const* source) {
  for(auto it = source->begin(); it != source->end(); ++it) target->push_back(*it);
}
// Search ranking can be disabled by an unranked peer. A provider must still
// own every record it supplies, including after that peer detaches.
static bool owns_ranking(Json const* table) {
  auto const* rows = &(*table)["search_rank"][2];
  auto const* tools = &(*table)["tools"];
  if(rows->size() != tools->size()) return false;
  std::set<std::string_view> names;
  for(auto tool = tools->cbegin(); tool != tools->cend(); ++tool) names.emplace(*(*tool)["alias"].get_ptr<std::string const*>());
  for(auto row = rows->cbegin(); row != rows->cend(); ++row)
    if(!row->is_array() || row->empty() || !(*row)[0].is_string() || !names.erase(*(*row)[0].get_ptr<std::string const*>())) return false;
  return names.empty();
}
Compiled compile(Installation const* installation, std::map<std::string, Id> members, Id generation, Projections const* views, std::string change,
                 CataloguePass pass) noexcept {
  Json document = {{"ok", true},
                   {"generation", generation},
                   {"expose_discovery_builtins", true},
                   {"tools", installation->host_tools},
                   {"manageable", Json::array()},
                   {"idle_probes", Json::object()},
                   {"dormant", Json::array()}};
  if(generation == 1 && !installation->withheld.empty())
    document["binding_groups"].push_back({{"id", installation->withheld}, {"host", installation->frozen_surface}, {"offered", ""}});
  std::set<std::string> claimed;
  std::map<std::string, std::set<std::string>> replaced;
  for(auto entry = installation->grants.cbegin(); entry != installation->grants.cend(); ++entry) {
    if(!entry->second.replacement) continue;
    auto const* slot = &*entry->second.replacement;
    const bool mounted = members.contains(entry->first);
    auto const* tools = &entry->second.spec.contract["tools"];
    auto direct = Json::parse(slot->host, nullptr, false);
    if(!direct.is_array() || direct.empty()) return "invalid host execution surface";
    for(auto name = direct.cbegin(); name != direct.cend(); ++name) {
      if(!name->is_object() || !name->contains("alias") || !(*name)["alias"].is_string()) return "invalid direct tool";
      auto alias = (*name)["alias"].get<std::string>();
      if(!claimed.insert(alias).second) return "overlapping tool replacement: " + alias;
      if(mounted) replaced[slot->base].insert(alias);
      auto row = read_range::first(tools->begin(), tools->end(), [alias = &(*name)["alias"]](Json const* tool) { return (*tool)["alias"] == *alias; });
      if(row == tools->end() || (*row)["mode"] != "direct" || !name->contains("input_schema") || !name->contains("description") ||
         !name->contains("canonical") || (*row)["canonical"] != (*name)["canonical"] || (*row)["description"] != (*name)["description"] ||
         (*row)[row->contains("provider_schema") ? "provider_schema" : "input_schema"] != (*name)["input_schema"])
        return "Execution provider contract mismatch. Check the direct tool declaration.";
    }
    std::size_t declared = 0;
    for(auto t = tools->begin(); t != tools->end(); ++t)
      if((*t)["mode"] == "direct") ++declared;
    if(declared != direct.size()) return "Execution provider contract mismatch. Unexpected direct tools.";
    if(generation == 1 || change == entry->first) {
      auto offered = mounted && launch::canonical_source(slot->file) ? read_resource(slot->file) : std::optional<std::string>{};
      if(mounted && !offered) return "Missing execution provider surface.";
      document["binding_groups"].push_back({{"id", entry->first}, {"host", slot->host}, {"offered", offered ? *transfer::move(offered) : std::string{}}});
    }
  }
  std::map<std::string, std::string> owners;
  std::map<std::string, std::string> timers;
  Json rank = installation->host_rank;
  bool ranked = true;
  wire_json::put(&document, "developer_guides", installation->host_guides);
  for(auto entry = installation->grants.begin(); entry != installation->grants.end(); ++entry) {
    auto const* provider = &entry->second;
    if(!provider->entry.empty()) document["manageable"].push_back(entry->first);
    bool mounted = members.contains(entry->first);
    Json merged;
    if(auto group = replaced.find(entry->first); group != replaced.end()) {
      wire_json::replace(&merged, provider->spec.contract);
      auto const* removed = &group->second;
      remove_rows(&merged["tools"],
                  [removed](Json const* tool) { return (*tool)["mode"] == "direct" && removed->contains(*(*tool)["alias"].get_ptr<std::string const*>()); });
      remove_rows(&merged["search_rank"][2], [removed](Json const* row) {
        return row->is_array() && !row->empty() && (*row)[0].is_string() && removed->contains(*(*row)[0].get_ptr<std::string const*>());
      });
    }
    if(views && mounted && provider->spec.contract.contains("projection") && !(pass == CataloguePass::before_projection && change == entry->first)) {
      auto view = views->find({entry->first, members.find(entry->first)->second});
      if(view == views->end()) return "missing projection: " + entry->first;
      wire_json::replace(&merged, provider->spec.contract);
      append_rows(&merged["tools"], &view->second["tools"]);
      if(!merged.contains("search_rank")) wire_json::put(&merged, "search_rank", view->second["search_rank"]);
      else {
        if(merged["search_rank"][1] != view->second["search_rank"][1]) return "incompatible projection ranking";
        append_rows(&merged["search_rank"][2], &view->second["search_rank"][2]);
      }
    }
    auto const* table = &(merged.is_null() ? provider->spec.contract : merged);
    if(mounted) {
      // An event-only device can hold a claim without owning a tool alias.
      if(!provider->entry.empty() && table->contains("post_events")) wire_json::put(&document["idle_probes"], entry->first, Json::array());
      if(table->contains("controls")) {
        auto exposed = (*table)["controls"];
        wire_json::put(&exposed, "binding", members.at(entry->first));
        document["controls"].push_back(transfer::move(exposed));
      }
      if(table->contains("developer_guides")) append_rows(&document["developer_guides"], &(*table)["developer_guides"]);
      if(table->contains("turn_destinations")) wire_json::put(&document, "turn_destinations", true);
      if(table->contains("deadline_peer")) {
        for(auto grant = installation->links.cbegin(); grant != installation->links.cend(); ++grant)
          if(grant->consumer == entry->first && members.contains(grant->provider) &&
             grant->service == (*table)["deadline_peer"].get_ref<std::string const&>() && !timers.emplace(entry->first, grant->provider).second)
            return "ambiguous service deadline grant";
      }
      if(table->contains("deadline") && (timers.contains(entry->first) || table->contains("controls"))) {
        wire_json::put(&document, "service_deadline", true);
        if(!document.contains("deadline_writes")) wire_json::put(&document, "deadline_writes", Json::array());
        append_rows(&document["deadline_writes"], &(*table)["deadline"]);
      }
      if(table->contains("search_rank") && !owns_ranking(table)) return "search rank does not cover provider tools";
      if(!table->contains("search_rank")) {
        if(!(*table)["tools"].empty()) ranked = false;
      } else if(rank.is_null()) wire_json::replace(&rank, (*table)["search_rank"]);
      else {
        if(rank[1] != (*table)["search_rank"][1]) return "search policy mismatch";
        append_rows(&rank[2], &(*table)["search_rank"][2]);
      }
    }
    if(provider->replacement && !mounted) continue;
    for(auto row : (*table)["tools"]) {
      auto alias = row["alias"].get<std::string>();
      if(row.contains("consent") && row["consent"] != "none") wire_json::put(&document, "turn_destinations", true);
      if(!mounted) {
        if(generation == 1 && row["mode"] == "direct")
          document["dormant"].push_back({{"alias", alias},
                                         {"canonical", row["canonical"]},
                                         {"description", row["description"]},
                                         {"input_schema", row.contains("provider_schema") ? row["provider_schema"] : row["input_schema"]}});
        continue;
      }
      if(!owners.emplace(alias, entry->first).second) return "duplicate plugin alias: " + alias;
      if(!provider->entry.empty()) document["idle_probes"][entry->first].push_back(alias);
      if(!provider->create && !row.contains("search_contract"))
        wire_json::put(&row, "search_contract",
                       {{"input_contract", row["input_schema"]},
                        {"use_when", row["use_when"]},
                        {"do_not_use_when", row["do_not_use_when"]},
                        {"tags", row["tags"]},
                        {"execution", {{"effect_kind", row["effect"]}, {"retry_policy", row["retry_policy"]}}}});
      if(row.contains("next_tool_hints") && row["next_tool_hints"].empty()) row.erase("next_tool_hints");
      document["tools"].push_back(transfer::move(row));
    }
  }
  if(!rank.is_null()) {
    wire_json::put(&rank, std::size_t{0}, generation);
    wire_json::put(&document, "search_rank", transfer::move(rank));
  }
  auto parsed = parse_tool_facet_manifest(document.dump());
  if(std::holds_alternative<std::string>(parsed)) return std::get<std::string>(transfer::move(parsed));
  auto result = std::get<DeclaredTools>(transfer::move(parsed));
  if(!ranked && result.manifest.search_rank) {
    auto partial = std::exchange(result.manifest.search_rank, {});
    if(execution::search::Index(*transfer::move(partial)).build_receipt().code != execution::CatalogCode::ok) return "search rank manifest rejected";
  }
  for(auto it = installation->grants.cbegin(); it != installation->grants.cend(); ++it)
    if(it->second.physical) result.manifest.composite_channels.push_back(it->first);
  auto* catalogue = &result.manifest.catalog;
  catalogue->vocabulary.insert(installation->vocabulary.begin(), installation->vocabulary.end());
  auto* declared_tools = &document["tools"];
  for(auto t = declared_tools->cbegin(); t != declared_tools->cend(); ++t) {
    if(!t->contains("domain_aliases")) continue;
    auto* aliases = &(*t)["domain_aliases"];
    if(!text(&*t, "domain") || !aliases->is_array()) return "invalid provider domain";
    auto* domain = (*t)["domain"].get_ptr<std::string const*>();
    for(auto key = aliases->begin(); key != aliases->end(); ++key) {
      if(!key->is_string()) return "invalid provider domain alias";
      auto [it, fresh] = catalogue->domain_aliases.emplace(key->get<std::string>(), *domain);
      if(!fresh && it->second != *domain) return "conflicting plugin domain alias";
    }
  }
  // The separate host discovery transaction owns the new registrations.
  // Keep the startup authorization vector stable after validating their idle probes.
  std::erase_if(result.manifest.manageable, [installation](std::string id) { return installation->discovered.contains(id); });
  // Preserve the same ordered management roster after a successful repair.
  if(generation == 1) result.manifest.withheld_group.assign(installation->withheld);
  if(!installation->refused.empty()) {
    for(auto it = installation->refused.cbegin(); it != installation->refused.cend(); ++it) result.manifest.manageable.push_back(it->first);
    std::ranges::sort(result.manifest.manageable);
  }
  Snapshot snapshot{{}, transfer::move(members), {}};
  // Settle producers before the scheduler that observes their writes.
  // Only members of this publication participate. A missing peer disarms
  // that service's work without suppressing independent review alarms.
  while(!timers.empty()) {
    auto front = read_range::first(timers.begin(), timers.end(), [timers = &timers](auto const* item) {
      return !read_range::any(timers->begin(), timers->end(), [item](auto const* other) { return other->second == item->first; });
    });
    if(front == timers.end()) return "cyclic service deadlines";
    snapshot.deadlines.push_back(front->first);
    timers.erase(front);
  }
  for(auto owner = owners.begin(); owner != owners.end(); ++owner) {
    auto rule = result.rules.find(owner->first);
    if(rule == result.rules.end()) return "missing plugin authorization";
    if(auto group = installation->policies.find(owner->second); group != installation->policies.end()) {
      auto policy = group->second.find(owner->first);
      if(policy != group->second.end()) result.manifest.policies.emplace(*policy);
    }
    snapshot.routes.emplace(owner->first, Route{std::exchange(owner->second, {}), std::exchange(rule->second, {})});
  }
  if(installation->validate_routes)
    if(auto error = installation->validate_routes(result.manifest)) return *transfer::move(error);
  return Publication{transfer::move(result).manifest, transfer::move(snapshot)};
}

// Most boots compile exactly one catalogue. Only on failure do we need to
// distinguish a bad host from an optional declaration or a conflict between
// otherwise valid devices. Every probe uses the real publication compiler.
namespace {
using StartupMembers = std::map<std::string, Id>;
using Refusals = std::map<std::string, std::string>;
struct Claims {
  std::map<std::string, std::vector<std::string>> aliases, targets, commands, actions, interactions;
  void collect(std::string id, Publication const* one) {
    for(auto it = one->snapshot.routes.cbegin(); it != one->snapshot.routes.cend(); ++it) {
      if(it->second.id != id) continue;
      aliases[it->first].push_back(id);
      targets[it->second.rule.canonical].push_back(id);
    }
    for(auto group = one->manifest.controls.cbegin(); group != one->manifest.controls.cend(); ++group) {
      if(group->owner != id) continue;
      for(auto row = group->declarations.cbegin(); row != group->declarations.cend(); ++row) {
        auto name = control::name_token(row->info.name);
        commands[name].push_back(id);
        for(auto alias = row->aliases.cbegin(); alias != row->aliases.cend(); ++alias) {
          auto key = control::name_token(*alias);
          if(!key.empty() && key != name) commands[key].push_back(id);
        }
      }
      for(auto row = group->actions.cbegin(); row != group->actions.cend(); ++row) actions[control::trim(row->kind)].push_back(id);
      for(auto key = group->interactions.cbegin(); key != group->interactions.cend(); ++key) interactions[*key].push_back(id);
    }
  }
  void conflicts(Refusals* refused) const {
    auto check = [refused](auto const* claims, std::string reason) {
      for(auto it = claims->cbegin(); it != claims->cend(); ++it) {
        if(it->second.size() < 2) continue;
        for(auto id = it->second.cbegin(); id != it->second.cend(); ++id) refused->try_emplace(*id, reason);
      }
    };
    check(&aliases, "duplicate plugin alias");
    check(&targets, "duplicate canonical target");
    check(&commands, "duplicate plugin command");
    check(&actions, "duplicate plugin action");
    check(&interactions, "duplicate plugin interaction");
  }
};

// Never elect an owner by filesystem or map order. First admit host bindings,
// then packaged providers and the explicitly bound replacement, then third-party
// devices. Members at one level are checked against the same immutable baseline.
struct Probe {
  Installation base;
  StartupMembers members;
  Refusals refused{};
  Compiled validate(Projections const* views) const { return compile(&base, members, 1, views); }
  void admit(Installation const* plan, StartupMembers const* enabled, Projections const* views, bool packaged) {
    Claims claims;
    std::vector<std::string> valid;
    for(auto it = plan->grants.cbegin(); it != plan->grants.cend(); ++it) {
      auto const* provider = &it->second;
      if(base.grants.contains(it->first) || (bool(provider->replacement) || (provider->builtin && !provider->physical)) != packaged) continue;
      base.grants.emplace(*it);
      if(enabled->contains(it->first)) members.emplace(it->first, 1);
      auto candidate = validate(views);
      members.erase(it->first);
      base.grants.erase(it->first);
      if(auto* failure = std::get_if<std::string>(&candidate)) {
        refused.emplace(it->first, std::exchange(*failure, {}));
        continue;
      }
      claims.collect(it->first, &std::get<Publication>(candidate));
      valid.push_back(it->first);
    }
    claims.conflicts(&refused);
    for(auto id = valid.cbegin(); id != valid.cend(); ++id) {
      if(refused.contains(*id)) continue;
      base.grants.emplace(*id, plan->grants.at(*id));
      if(enabled->contains(*id)) members.emplace(*id, 1);
      // Rank, domain and other composite constraints can fail only in combination.
      auto result = validate(views);
      if(auto* failure = std::get_if<std::string>(&result)) {
        refused.emplace(*id, std::exchange(*failure, {}));
        members.erase(*id);
        base.grants.erase(*id);
      }
    }
  }
};
}
Compiled startup_catalogue(Installation* plan, StartupMembers members, Projections const* views) noexcept {
  auto complete = compile(plan, members, 1, views);
  if(std::holds_alternative<Publication>(complete)) return complete;
  Probe probe{*plan, members};
  for(auto it = plan->grants.cbegin(); it != plan->grants.cend(); ++it) {
    if(it->second.create || it->second.spec.scoped_manifest) continue;
    probe.base.grants.erase(it->first);
    probe.members.erase(it->first);
  }
  auto host = probe.validate(views);
  if(std::holds_alternative<std::string>(host)) return host;
  probe.admit(plan, &members, views, true);
  probe.admit(plan, &members, views, false);
  if(probe.refused.empty()) return complete;
  for(auto it = probe.refused.cbegin(); it != probe.refused.cend(); ++it) {
    auto const* id = &it->first;
    auto const* device = &plan->grants.at(*id);
    members.erase(*id);
    stdio::line(stderr, {"plugin hub: ", id->c_str(), ": ", it->second.c_str(), ", catalogue refused"});
    if(!device->physical) plan->refusal_reasons.emplace(*it);
    // Before launch an invalid descriptor grants no rights. After handshake
    // keep its session owner for orderly retirement and later repair.
    if(!views || device->physical) {
      if(device->replacement) plan->withheld.assign(*id);
      if(!device->physical) plan->refused.emplace(*id, device->entry);
      plan->grants.erase(*id);
    }
  }
  // Candidate order is dependency-first.
  for(auto it = plan->candidates.cbegin(); it != plan->candidates.cend(); ++it) {
    if(!members.contains(it->id)) continue;
    for(auto dep = it->dependencies.cbegin(); dep != it->dependencies.cend(); ++dep) {
      if(members.contains(*dep)) continue;
      plan->refusal_reasons.try_emplace(it->id, "dependency unavailable: " + *dep);
      members.erase(it->id);
      break;
    }
  }
  return compile(plan, transfer::move(members), 1, views);
}
}
