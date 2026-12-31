#include <lease/lease.hpp>
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/drain.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "plugin_roster.hpp"
#include "../plugins/device_declaration.hpp"
#include "channel_provider_roster.hpp"
#include "../history/l3_provider_id.hpp"
#include "plugin_dependency.hpp"
#include "pal_native/prompt_ir.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/text_trim.hpp"
#include <toml++/toml.hpp>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <map>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND) || TOML_EXCEPTIONS
#error Native cold plugin config requires explicit outcomes
#endif

namespace pal::native_v1::config::plugins {
namespace {
namespace fs = std::filesystem;
using File = std::variant<std::string, RosterFault>;
constexpr auto limit = 1024 * 1024;
bool package_id(std::string_view value) {
  auto alnum = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
  return !value.empty() && value.size() <= 128 && alnum(value.front()) &&
         std::ranges::all_of(value, [alnum](char c) { return alnum(c) || c == '.' || c == '_' || c == '-'; });
}
RosterFault invalid_manifest(Source source, std::optional<std::string> key) {
  return {RosterStage::declaration, source, key && package_id(*key) ? *transfer::move(key) : std::string{}};
}
bool safe_text(std::string_view value) {
  return !value.empty() && value.size() <= 4096 && utf8::valid_utf8(value) && text::strip(std::string(value)) == value &&
         std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; });
}
bool absent(fs::file_status status, std::error_code error) {
  return status.type() == fs::file_type::not_found && (!error || error == std::errc::no_such_file_or_directory);
}
struct Directory {
  bool missing;
  std::optional<RosterFault> fault;
};
Directory directory_kind(fs::path path, Source source) {
  std::error_code ec;
  auto status = fs::symlink_status(path, ec);
  if(absent(status, ec)) return {true, {}};
  if(ec || !fs::is_directory(status)) return {false, RosterFault{RosterStage::directory, source, {}, ec.value()}};
  return {false, {}};
}
File bounded_file(fs::path path, Source source, RosterStage stage) {
  int fd = ::pal::native_v1::posix::open_file(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if(fd < 0) return RosterFault{stage, source, {}, errno};
  auto fail = [fd, source, stage](int system) -> File {
    ::close(fd);
    return RosterFault{stage, source, {}, system};
  };
  struct stat info{};
  if(::fstat(fd, &info)) return fail(errno);
  if(!S_ISREG(info.st_mode) || info.st_size < 0 || info.st_size > limit) return fail(EINVAL);
  std::string bytes;
  bytes.reserve(static_cast<std::size_t>(info.st_size));
  char chunk[4096];
  for(;;) {
    auto count = ::read(fd, chunk, sizeof(chunk));
    if(count < 0 && errno == EINTR) continue;
    if(count < 0) return fail(errno);
    if(static_cast<std::size_t>(count) > limit - bytes.size()) return fail(EFBIG);
    if(!count) break;
    bytes.append(chunk, static_cast<std::size_t>(count));
  }
  if(::close(fd)) return RosterFault{stage, source, {}, errno};
  return bytes;
}
bool module_name(std::string_view value);
using ManifestRead = std::variant<ManifestFacts, RosterFault>;
ManifestRead read_manifest(fs::path path, Source source) {
  auto file = bounded_file(transfer::move(path), source, RosterStage::file);
  if(std::holds_alternative<RosterFault>(file)) return std::get<RosterFault>(transfer::move(file));
  auto contents = std::get<std::string>(transfer::move(file));
  auto parsed = toml::parse(std::string_view(contents));
  if(!parsed) {
    auto location = parsed.error().source().begin;
    return RosterFault{RosterStage::syntax, source, {}, 0, location.line, location.column};
  }
  auto* table = &parsed.table();
  auto id = (*table)["plugin_id"].value<std::string>();
  auto version = (*table)["version"].value<std::string>();
  // The executable entrypoint is checked for presence only; it never
  // escapes this parser, enters a plan, or participates in any import.
  auto entry = (*table)["entrypoint"].value<std::string>();
  auto protocol = (*table)["lifecycle_protocol"].value<std::string>();
  if(!id || !package_id(*id) || !version || !safe_text(*version) || !entry || !safe_text(*entry) || !protocol || text::strip(*protocol) != "raii.v1")
    return invalid_manifest(source, transfer::move(id));
  ManifestFacts result{source, *id, {}, *transfer::move(version)};
  if(table->contains("module_id")) {
    auto module = (*table)["module_id"].value<std::string>();
    if(!module) return invalid_manifest(source, transfer::move(id));
    result.module.assign(module->empty() ? result.id : text::strip(*transfer::move(module)));
  } else result.module.assign(result.id);
  if(!safe_text(result.module)) return invalid_manifest(source, transfer::move(id));
  if(table->contains("enabled_by_default")) {
    auto* enabled = (*table)["enabled_by_default"].as_boolean();
    if(!enabled) return invalid_manifest(source, transfer::move(id));
    result.enabled_default = enabled->get();
  }
  auto strings = [](toml::node_view<toml::node> node, std::vector<std::string>* output, bool unique) {
    if(!node) return true;
    auto* array = node.as_array();
    if(!array || array->size() > 4096) return false;
    std::set<std::string> seen;
    for(auto item = (*array).begin(); item != (*array).end(); ++item) {
      auto value = item->value<std::string>();
      if(!value) return false;
      if(!unique) {
        value.emplace(text::strip(std::exchange(*value, {})));
        if(value->empty()) continue;
      }
      if(!safe_text(*value)) return false;
      if(unique && !seen.insert(*value).second) return false;
      output->push_back(*transfer::move(value));
    }
    return true;
  };
  if(!strings((*table)["requires_plugins"], &result.requires_plugins, false) || !strings((*table)["requires_ports"], &result.requires_ports, false))
    return invalid_manifest(source, transfer::move(id));
  if(table->contains("channel") && (!(*table)["channel"].is_table() || !strings((*table)["channel"]["endpoint_types"], &result.channel_types, true)))
    return invalid_manifest(source, transfer::move(id));
  if(table->contains("device")) {
    auto* device = (*table)["device"].as_table();
    if(!device || device->size() != 1 || !device->contains("interfaces") || !strings((*device)["interfaces"], &result.interfaces, true) ||
       result.interfaces.empty())
      return invalid_manifest(source, transfer::move(id));
  }
  if(table->contains("native_memory")) {
    auto* declaration = (*table)["native_memory"].as_table();
    if(!declaration || declaration->size() != 3) return invalid_manifest(source, transfer::move(id));
    auto provider = (*declaration)["provider"].value<std::string>();
    auto module = (*declaration)["module"].value<std::string>();
    auto* index = (*declaration)["index_refresh"].as_boolean();
    if(!provider || !package_id(*provider) || !memory::valid_provider_id(*provider) || result.module != "l3." + *provider || !module || !module_name(*module) ||
       !index)
      return invalid_manifest(source, transfer::move(id));
    result.native_memory.emplace(NativeMemoryManifest{*transfer::move(provider), *transfer::move(module), index->get()});
  }
  if(table->contains("uninstall")) {
    if(!(*table)["uninstall"].is_table()) return invalid_manifest(source, transfer::move(id));
    auto data = (*table)["uninstall"]["data_paths"];
    if(data) {
      auto* array = data.as_array();
      if(!array || array->size() > 4096) return invalid_manifest(source, transfer::move(id));
      for(auto value = (*array).begin(); value != (*array).end(); ++value)
        if(!value->as<std::string>()) return invalid_manifest(source, transfer::move(id));
    }
  }
  return result;
}
using Removal = std::variant<bool, RosterFault>;
Removal observe_removal(fs::path root, std::string id) {
  // Identity has been admitted above; no path/entrypoint is accepted
  // from the package record. Only its existing removal status is read.
  for(auto folder : {root / "packages", root / "packages/records"}) {
    auto info = directory_kind(transfer::move(folder), Source::third_party);
    if(info.fault) {
      auto fault = transfer::move(info).fault;
      fault->stage = RosterStage::removal_record;
      fault->identity.assign(id);
      return *fault;
    }
    if(info.missing) return false;
  }
  auto path = root / "packages/records" / ("plugin-" + id + ".json");
  std::error_code ec;
  auto status = fs::symlink_status(path, ec);
  if(absent(status, ec)) return false;
  if(ec || !fs::is_regular_file(status)) return RosterFault{RosterStage::removal_record, Source::third_party, transfer::move(id), ec.value()};
  auto file = bounded_file(transfer::move(path), Source::third_party, RosterStage::removal_record);
  if(std::holds_alternative<RosterFault>(file)) return std::get<RosterFault>(transfer::move(file));
  auto members = ir::split_json_object_strict(std::get<std::string>(transfer::move(file)));
  auto* object = std::get_if<ir::JsonObjectMembers>(&members);
  if(!object) return RosterFault{RosterStage::removal_record, Source::third_party, transfer::move(id)};
  auto found = std::ranges::find(*object, "status", &ir::JsonObjectMember::key);
  if(found == object->end()) return RosterFault{RosterStage::removal_record, Source::third_party, transfer::move(id)};
  auto parsed = ir::parse_json(found->value);
  auto* status_value = std::get_if<ir::Json>(&parsed);
  if(!status_value || !status_value->is_string()) return RosterFault{RosterStage::removal_record, Source::third_party, transfer::move(id)};
  return *status_value == "uninstalling" || *status_value == "cleanup_failed" || *status_value == "uninstalled";
}
// Only the scanner can issue a relative location. It never grants an identity.
std::string location(Source source, std::string name) { return std::string(source == Source::first_party ? "plugins/_builtin/" : "plugins/community/") + name; }
struct Scan {
  Issues issues;
  std::map<std::pair<Source, std::string>, std::string> origins;
  std::vector<ManifestFacts> manifests;
  std::optional<RosterFault> collect(fs::path root, Source source) {
    auto folder = root / "plugins" / (source == Source::first_party ? "_builtin" : "community");
    auto info = directory_kind(folder, source);
    if(info.fault) return transfer::move(info).fault;
    if(info.missing) return {};
    std::error_code ec;
    std::vector<fs::path> paths;
    fs::directory_iterator it(folder, ec), end;
    for(; !ec && it != end; it.increment(ec)) {
      auto status = it->symlink_status(ec);
      if(ec) break;
      if(fs::is_symlink(status)) {
        issues.push_back({location(source, it->path().filename().string()), {RosterStage::directory, source}});
        continue;
      }
      if(!fs::is_directory(status)) continue;
      auto manifest = it->path() / "plugin.toml";
      auto observed = fs::symlink_status(manifest, ec);
      if(absent(observed, ec)) {
        ec.clear();
        // A staged package with an executable declaration is still visible
        // when its manifest went missing. Ignore unrelated directories.
        auto descriptor = fs::symlink_status(it->path() / "sidecar.json", ec);
        if(!absent(descriptor, ec)) issues.push_back({location(source, it->path().filename().string()), {RosterStage::file, source, {}, ENOENT}});
        ec.clear();
        continue;
      }
      if(ec || !fs::is_regular_file(observed)) {
        issues.push_back({location(source, it->path().filename().string()), {RosterStage::file, source, {}, ec.value()}});
        ec.clear();
        continue;
      }
      if(paths.size() >= 4096) return RosterFault{RosterStage::directory, source, {}, EFBIG};
      paths.push_back(transfer::move(manifest));
    }
    if(ec) return RosterFault{RosterStage::directory, source, {}, ec.value()};
    std::ranges::sort(paths);
    for(auto path : transfer::Drain{transfer::move(paths)}) {
      auto path_key = location(source, path.parent_path().filename().string());
      auto parsed = read_manifest(transfer::move(path), source);
      if(std::holds_alternative<RosterFault>(parsed)) {
        issues.push_back({transfer::move(path_key), std::get<RosterFault>(transfer::move(parsed))});
        continue;
      }
      auto facts = std::get<ManifestFacts>(transfer::move(parsed));
      if(source == Source::third_party && path_key != location(source, facts.id)) {
        issues.push_back({transfer::move(path_key), {RosterStage::declaration, source}});
        continue;
      }
      if(!origins.emplace(std::pair{source, facts.id}, path_key).second) {
        issues.push_back({transfer::move(path_key), {RosterStage::duplicate, source, facts.id}});
        continue;
      }
      manifests.push_back(transfer::move(facts));
    }
    return {};
  }
};

bool module_name(std::string_view value) {
  if(!safe_text(std::string(value))) return false;
  bool first = true;
  for(char raw_byte : value) {
    auto c = static_cast<unsigned char>(raw_byte);
    if(c == '.') {
      if(first) return false;
      first = true;
      continue;
    }
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    if(!letter && (first || c < '0' || c > '9')) return false;
    first = false;
  }
  return !first;
}
bool provider_archive(std::string name) {
  for(auto c = name.begin(); c != name.end(); ++c)
    if(*c >= 'A' && *c <= 'Z') *c = static_cast<char>(*c - 'A' + 'a');
  return name.starts_with('.') || name.find(".bak") != name.npos || name.find(".backup") != name.npos || name.find("-backup-") != name.npos ||
         name.find(".packaged-backup-") != name.npos;
}
using RuntimeManifestRead = std::variant<RuntimeChannelManifest, RosterFault>;
RuntimeManifestRead read_channel_manifest(fs::path path) {
  constexpr auto source = Source::third_party;
  auto file = bounded_file(path, source, RosterStage::file);
  if(std::holds_alternative<RosterFault>(file)) return std::get<RosterFault>(transfer::move(file));
  auto parsed = toml::parse(std::string_view(std::get<std::string>(file)));
  if(!parsed) {
    auto location = parsed.error().source().begin;
    return RosterFault{RosterStage::syntax, source, {}, 0, location.line, location.column};
  }
  auto* table = &parsed.table();
  auto id = (*table)["provider_id"].value<std::string>();
  auto version = (*table)["version"].value<std::string>();
  if(!id && table->contains("provider_id")) return invalid_manifest(source, transfer::move(id));
  if(!version && table->contains("version")) return invalid_manifest(source, transfer::move(id));
  if(!id) id.emplace(path.parent_path().filename().string());
  if(!version) version.emplace("0.1.0");
  if(!package_id(*id) || !safe_text(*version)) return invalid_manifest(source, transfer::move(id));
  RuntimeChannelManifest out{*id, *transfer::move(version)};
  if(table->contains("enabled") || table->contains("enabled_by_default")) {
    auto* enabled = (*table)[table->contains("enabled") ? "enabled" : "enabled_by_default"].as_boolean();
    if(!enabled) return invalid_manifest(source, transfer::move(id));
    out.enabled = enabled->get();
  }
  // Old packages have no declarative native channel surface. They may
  // remain installed, but cannot provide a fabricated native contract.
  if(!table->contains("native_physical")) return out;
  auto* native = (*table)["native_physical"].as_table();
  if(!native || native->size() != 2) return invalid_manifest(source, transfer::move(id));
  auto module = (*native)["module"].value<std::string>();
  auto* types = (*native)["endpoint_types"].as_array();
  if(!module || !module_name(*module) || !types || types->empty() || types->size() > 64) return invalid_manifest(source, transfer::move(id));
  std::set<std::string> seen;
  for(auto node = (*types).cbegin(); node != (*types).cend(); ++node) {
    auto type = node->value<std::string>();
    if(!type || !package_id(*type) || *type == "socket" || *type == "null" || !seen.insert(*type).second) return invalid_manifest(source, transfer::move(id));
    out.channel_types.push_back(*transfer::move(type));
  }
  out.native_module.assign(*transfer::move(module));
  return out;
}
}
RuntimeChannelRosterResult observe_channel_provider_roster(fs::path root, Issues* issues) {
  constexpr auto source = Source::third_party;
  for(auto folder : {root / "channel", root / "channel/providers"}) {
    auto info = directory_kind(transfer::move(folder), source);
    if(info.fault) return *transfer::move(info).fault;
    if(info.missing) return RuntimeChannelRoster{};
  }
  auto folder = root / "channel/providers";
  struct ProviderFiles {
    std::vector<fs::path> paths;
    std::optional<RosterFault> add(fs::path path) {
      std::error_code ec;
      auto observed = fs::symlink_status(path, ec);
      if(absent(observed, ec)) return {};
      if(ec || !fs::is_regular_file(observed)) return RosterFault{RosterStage::file, source, {}, ec.value()};
      if(paths.size() >= 4096) return RosterFault{RosterStage::directory, source, {}, EFBIG};
      paths.push_back(transfer::move(path));
      return {};
    }
  } files;
  if(auto fault = files.add(folder / "provider.toml")) {
    if(!issues) return *fault;
    issues->push_back({"channel/providers", *fault, true});
  }
  std::error_code ec;
  fs::directory_iterator it(folder, ec), end;
  for(; !ec && it != end; it.increment(ec)) {
    if(provider_archive(it->path().filename().string())) continue;
    auto status = it->symlink_status(ec);
    if(ec) break;
    if(fs::is_symlink(status)) {
      if(!issues) return RosterFault{RosterStage::directory, source};
      issues->push_back({"channel/providers/" + it->path().filename().string(), {RosterStage::directory, source}, true});
      continue;
    }
    if(!fs::is_directory(status)) continue;
    auto count = files.paths.size();
    if(auto fault = files.add(it->path() / "provider.toml")) {
      if(!issues) return *fault;
      issues->push_back({"channel/providers/" + it->path().filename().string(), *fault, true});
    } else if(issues && count == files.paths.size()) {
      auto descriptor = fs::symlink_status(it->path() / "sidecar.json", ec);
      if(!absent(descriptor, ec)) issues->push_back({"channel/providers/" + it->path().filename().string(), {RosterStage::file, source, {}, ENOENT}, true});
      ec.clear();
    }
  }
  if(ec) return RosterFault{RosterStage::directory, source, {}, ec.value()};
  std::ranges::sort(files.paths);
  RuntimeChannelRoster result;
  std::map<std::string, std::string> ids;
  std::map<std::string, std::string> kinds;
  std::set<std::string> conflicts;
  for(auto path : transfer::Drain{transfer::move(files).paths}) {
    auto key = path.parent_path().lexically_relative(root).string();
    auto parsed = read_channel_manifest(transfer::move(path));
    if(std::holds_alternative<RosterFault>(parsed)) {
      if(!issues) return std::get<RosterFault>(transfer::move(parsed));
      issues->push_back({transfer::move(key), std::get<RosterFault>(transfer::move(parsed)), true});
      continue;
    }
    auto row = std::get<RuntimeChannelManifest>(transfer::move(parsed));
    row.location.assign(key);
    if(!ids.emplace(row.id, key).second) {
      if(!issues) return RosterFault{RosterStage::duplicate, source, row.id};
      conflicts.insert(row.id);
      issues->push_back({transfer::move(key), {RosterStage::duplicate, source, row.id}, true});
      continue;
    }
    for(auto kind = row.channel_types.cbegin(); kind != row.channel_types.cend(); ++kind) {
      auto [it, fresh] = kinds.emplace(*kind, row.id);
      if(!fresh) {
        conflicts.insert(it->second);
        conflicts.insert(row.id);
      }
    }
    result.push_back(transfer::move(row));
  }
  for(auto id = conflicts.cbegin(); id != conflicts.cend(); ++id) {
    if(!issues) return RosterFault{RosterStage::duplicate, source, *id};
    issues->push_back({ids.at(*id), {RosterStage::duplicate, source, *id}, true});
    auto it = std::ranges::find(result, *id, &RuntimeChannelManifest::id);
    if(it != result.end()) result.erase(it);
  }
  return result;
}
RuntimeChannelRosterResult observe_channel_provider_roster(fs::path root) { return observe_channel_provider_roster(transfer::move(root), nullptr); }
enum class ScanPurpose { inspect, mount };
static RosterResult scan_roster(fs::path root, Snapshot preferences, ScanPurpose purpose) {
  auto info = directory_kind(root / "plugins", Source::first_party);
  if(info.fault) return *transfer::move(info).fault;
  Scan scan;
  if(!info.missing) {
    if(auto fault = scan.collect(root, Source::first_party)) return *fault;
    if(auto fault = scan.collect(root, Source::third_party)) return *fault;
  }
  std::set<std::pair<Source, std::string>> duplicates;
  for(auto issue = scan.issues.cbegin(); issue != scan.issues.cend(); ++issue)
    if(issue->fault.stage == RosterStage::duplicate) duplicates.emplace(issue->fault.source, issue->fault.identity);
  std::vector<RosterRow> rows;
  std::map<std::string, std::size_t, std::less<>> index;
  for(auto manifest : transfer::Drain{std::exchange(scan.manifests, {})}) {
    const auto key = std::pair{manifest.source, manifest.id};
    if(index.contains(manifest.id) || duplicates.contains(key)) {
      scan.issues.push_back({scan.origins.at(key), {RosterStage::duplicate, manifest.source, manifest.id}});
      continue;
    }
    // Offline inspection can describe legacy ports without granting them.
    // An explicit device interface is binding in both paths.
    const bool community_service = manifest.source == Source::third_party && manifest.channel_types.empty() && !manifest.native_memory;
    const bool require_service = !manifest.interfaces.empty() || (purpose == ScanPurpose::mount && community_service);
    if(require_service && !::pal::native_v1::plugins::device_service(lease::access::make_ro(std::as_const(manifest)))) {
      scan.issues.push_back({scan.origins.at(key), {RosterStage::unsupported, manifest.source, manifest.id}});
      continue;
    }
    RosterRow row{transfer::move(manifest)};
    auto* id = &row.manifest.id;
    row.enabled = row.manifest.enabled_default;
    if(row.manifest.source == Source::first_party) {
      auto found = std::ranges::find(preferences.preferences, *id, &Preference::id);
      if(found != preferences.preferences.end() && found->enabled) {
        row.enabled = *found->enabled;
        row.enabled_source = EnabledSource::first_party_preference;
      }
    } else {
      auto removal = observe_removal(root, *id);
      if(std::holds_alternative<RosterFault>(removal)) {
        scan.issues.push_back({scan.origins.at(key), std::get<RosterFault>(transfer::move(removal))});
        continue;
      }
      row.removal_pending = std::get<bool>(removal);
      auto installed = std::ranges::find(preferences.bundles, *id, &Bundle::id);
      if(installed != preferences.bundles.end()) {
        row.enabled = installed->enabled;
        row.enabled_source = EnabledSource::installed_preference;
      } else {
        auto retained = std::ranges::find(preferences.retained, *id, &Preference::id);
        if(retained != preferences.retained.end() && retained->enabled) {
          row.enabled = *retained->enabled;
          row.enabled_source = EnabledSource::retained_preference;
        }
      }
    }
    index.emplace(*id, rows.size());
    rows.push_back(transfer::move(row));
  }
  // Reuse the live dependency planner. Removed declarations are absent
  // from cold admission, just as in the previous cold graph.
  Roster result;
  for(;;) {
    plugin_dependency::Query graph{{}, plugin_dependency::Topological{}};
    for(auto row = rows.cbegin(); row != rows.cend(); ++row)
      if(!row->removal_pending) graph.nodes.push_back({row->manifest.id, row->manifest.requires_plugins, row->manifest.requires_ports});
    auto planned = plugin_dependency::plan(transfer::move(graph));
    if(planned.code != plugin_dependency::Code::ok) {
      auto bad = std::ranges::find(rows, planned.diagnostic, &RosterRow::identity);
      if(bad == rows.end()) return RosterFault{RosterStage::declaration, Source{}, std::exchange(planned.diagnostic, {})};
      auto src = bad->manifest.source;
      scan.issues.push_back({scan.origins.at({src, planned.diagnostic}), {RosterStage::dependency_cycle, src, planned.diagnostic}});
      rows.erase(bad);
      continue;
    }
    lease::access::make_rw(result.dependency_order).assign(std::exchange(planned.values, {}));
    for(auto missing = planned.missing.begin(); missing != planned.missing.end(); ++missing)
      result.missing.push_back({std::exchange(missing->plugin, {}), std::exchange(missing->dependency, {})});
    break;
  }
  lease::access::make_rw(result.rows).assign(transfer::move(rows));
  lease::access::make_rw(result.issues).assign(std::exchange(scan.issues, {}));
  for(auto bundle = preferences.bundles.cbegin(); bundle != preferences.bundles.cend(); ++bundle) {
    auto found = std::ranges::find(result.rows, bundle->id, &RosterRow::identity);
    if(found == result.rows.end() || found->manifest.source != Source::third_party) result.persisted_without_manifest.push_back(bundle->id);
  }
  std::ranges::sort(result.rows, {}, &RosterRow::identity);
  return result;
}
RosterResult inventory(fs::path root, Snapshot preferences) { return scan_roster(transfer::move(root), transfer::move(preferences), ScanPurpose::mount); }
RosterResult observe_roster(fs::path root, Snapshot preferences) {
  auto value = scan_roster(transfer::move(root), transfer::move(preferences), ScanPurpose::inspect);
  if(auto* roster = std::get_if<Roster>(&value); roster && !roster->issues.empty()) return std::get<Roster>(transfer::move(value)).issues.front().fault;
  return value;
}
}
