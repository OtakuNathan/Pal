#include "plugin_roster.hpp"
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
    auto alnum = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    return !value.empty() && value.size() <= 128 && alnum(value.front()) &&
           std::ranges::all_of(value, [&](unsigned char c) {
               return alnum(c) || c == '.' || c == '_' || c == '-';
           });
}
bool safe_text(std::string const& value) {
    return !value.empty() && value.size() <= 4096 && utf8::valid_utf8(value) &&
           text::strip(value) == value &&
           std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; });
}
bool absent(fs::file_status status, std::error_code error) {
    return status.type() == fs::file_type::not_found &&
           (!error || error == std::errc::no_such_file_or_directory);
}
std::optional<RosterFault> directory_kind(fs::path path, Source source, bool& missing) {
    std::error_code ec;
    auto status = fs::symlink_status(path, ec);
    missing = absent(status, ec);
    if (!missing && (ec || !fs::is_directory(status)))
        return RosterFault{RosterStage::directory, source, {}, ec.value()};
    return {};
}
File bounded_file(fs::path path, Source source, RosterStage stage) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return RosterFault{stage, source, {}, errno};
    auto fail = [&](int system) -> File {
        ::close(fd);
        return RosterFault{stage, source, {}, system};
    };
    struct stat info{};
    if (::fstat(fd, &info))
        return fail(errno);
    if (!S_ISREG(info.st_mode) || info.st_size < 0 || info.st_size > limit)
        return fail(EINVAL);
    std::string bytes;
    bytes.reserve(static_cast<std::size_t>(info.st_size));
    char chunk[4096];
    for (;;) {
        auto count = ::read(fd, chunk, sizeof(chunk));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            return fail(errno);
        if (static_cast<std::size_t>(count) > limit - bytes.size())
            return fail(EFBIG);
        if (!count)
            break;
        bytes.append(chunk, static_cast<std::size_t>(count));
    }
    if (::close(fd))
        return RosterFault{stage, source, {}, errno};
    return bytes;
}
bool module_name(std::string_view value);
using ManifestRead = std::variant<ManifestFacts, RosterFault>;
ManifestRead read_manifest(fs::path path, Source source) {
    auto file = bounded_file(std::move(path), source, RosterStage::file);
    if (auto* failure = std::get_if<RosterFault>(&file))
        return *failure;
    auto contents = std::get<std::string>(std::move(file));
    auto parsed = toml::parse(std::string_view(contents));
    if (!parsed) {
        auto location = parsed.error().source().begin;
        return RosterFault{RosterStage::syntax, source, {}, 0, location.line, location.column};
    }
    auto& table = parsed.table();
    auto id = table["plugin_id"].value<std::string>();
    auto version = table["version"].value<std::string>();
    // The executable entrypoint is checked for presence only; it never
    // escapes this parser, enters a plan, or participates in any import.
    auto entry = table["entrypoint"].value<std::string>();
    auto protocol = table["lifecycle_protocol"].value<std::string>();
    auto bad = [&]() -> ManifestRead {
        return RosterFault{RosterStage::declaration, source,
                           id && package_id(*id) ? *id : std::string{}};
    };
    if (!id || !package_id(*id) || !version || !safe_text(*version) || !entry ||
        !safe_text(*entry) || !protocol || text::strip(*protocol) != "raii.v1")
        return bad();
    ManifestFacts result{source, *id, {}, std::move(*version)};
    if (table.contains("module_id")) {
        auto module = table["module_id"].value<std::string>();
        if (!module)
            return bad();
        result.module = module->empty() ? result.id : text::strip(std::move(*module));
    } else
        result.module = result.id;
    if (!safe_text(result.module))
        return bad();
    if (table.contains("enabled_by_default")) {
        auto* enabled = table["enabled_by_default"].as_boolean();
        if (!enabled)
            return bad();
        result.enabled_default = enabled->get();
    }
    auto strings = [](toml::node_view<toml::node> node, std::vector<std::string>& output,
                      bool unique) {
        if (!node)
            return true;
        auto* array = node.as_array();
        if (!array || array->size() > 4096)
            return false;
        std::set<std::string> seen;
        for (auto& item : *array) {
            auto value = item.value<std::string>();
            if (!value)
                return false;
            if (!unique) {
                *value = text::strip(std::move(*value));
                if (value->empty())
                    continue;
            }
            if (!safe_text(*value))
                return false;
            if (unique && !seen.insert(*value).second)
                return false;
            output.push_back(std::move(*value));
        }
        return true;
    };
    if (!strings(table["requires_plugins"], result.requires_plugins, false) ||
        !strings(table["requires_ports"], result.requires_ports, false))
        return bad();
    if (table.contains("channel") &&
        (!table["channel"].is_table() ||
         !strings(table["channel"]["endpoint_types"], result.channel_types, true)))
        return bad();
    if (table.contains("native_memory")) {
        auto* declaration = table["native_memory"].as_table();
        if (!declaration || declaration->size() != 3)
            return bad();
        auto provider = (*declaration)["provider"].value<std::string>();
        auto module = (*declaration)["module"].value<std::string>();
        auto* index = (*declaration)["index_refresh"].as_boolean();
        if (!provider || !package_id(*provider) || !memory::valid_provider_id(*provider) ||
            result.module != "l3." + *provider || !module || !module_name(*module) || !index)
            return bad();
        result.native_memory =
            NativeMemoryManifest{std::move(*provider), std::move(*module), index->get()};
    }
    if (table.contains("uninstall")) {
        if (!table["uninstall"].is_table())
            return bad();
        auto data = table["uninstall"]["data_paths"];
        if (data) {
            auto* array = data.as_array();
            if (!array || array->size() > 4096)
                return bad();
            for (auto& value : *array)
                if (!value.is_string())
                    return bad();
        }
    }
    return result;
}
using Removal = std::variant<bool, RosterFault>;
Removal observe_removal(fs::path root, std::string id) {
    // Identity has been admitted above; no path/entrypoint is accepted
    // from the package record. Only its existing removal status is read.
    bool missing;
    for (auto folder : {root / "packages", root / "packages/records"}) {
        if (auto fault = directory_kind(std::move(folder), Source::third_party, missing)) {
            fault->stage = RosterStage::removal_record;
            fault->identity = id;
            return *fault;
        }
        if (missing)
            return false;
    }
    auto path = root / "packages/records" / ("plugin-" + id + ".json");
    std::error_code ec;
    auto status = fs::symlink_status(path, ec);
    if (absent(status, ec))
        return false;
    if (ec || !fs::is_regular_file(status))
        return RosterFault{RosterStage::removal_record, Source::third_party, std::move(id),
                           ec.value()};
    auto file = bounded_file(std::move(path), Source::third_party, RosterStage::removal_record);
    if (auto* failure = std::get_if<RosterFault>(&file))
        return *failure;
    auto members = ir::split_json_object_strict(std::get<std::string>(std::move(file)));
    auto* object = std::get_if<ir::JsonObjectMembers>(&members);
    if (!object)
        return RosterFault{RosterStage::removal_record, Source::third_party, std::move(id)};
    auto found = std::ranges::find(*object, "status", &ir::JsonObjectMember::key);
    if (found == object->end())
        return RosterFault{RosterStage::removal_record, Source::third_party, std::move(id)};
    auto parsed = ir::parse_json(found->value);
    auto* status_value = std::get_if<ir::Json>(&parsed);
    if (!status_value || !status_value->is_string())
        return RosterFault{RosterStage::removal_record, Source::third_party, std::move(id)};
    return *status_value == "uninstalling" || *status_value == "cleanup_failed" ||
           *status_value == "uninstalled";
}
std::optional<RosterFault> scan(fs::path root, Source source, std::vector<ManifestFacts>& out) {
    auto folder = root / "plugins" / (source == Source::first_party ? "_builtin" : "community");
    bool missing;
    if (auto fault = directory_kind(folder, source, missing))
        return fault;
    if (missing)
        return {};
    std::error_code ec;
    std::vector<fs::path> paths;
    fs::directory_iterator it(folder, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        auto status = it->symlink_status(ec);
        if (ec)
            break;
        if (fs::is_symlink(status))
            return RosterFault{RosterStage::directory, source};
        if (!fs::is_directory(status))
            continue;
        auto manifest = it->path() / "plugin.toml";
        auto observed = fs::symlink_status(manifest, ec);
        if (absent(observed, ec)) {
            ec.clear();
            continue;
        }
        if (ec || !fs::is_regular_file(observed))
            return RosterFault{RosterStage::file, source, {}, ec.value()};
        if (paths.size() >= 4096)
            return RosterFault{RosterStage::directory, source, {}, EFBIG};
        paths.push_back(std::move(manifest));
    }
    if (ec)
        return RosterFault{RosterStage::directory, source, {}, ec.value()};
    std::ranges::sort(paths);
    for (auto& path : paths) {
        auto parsed = read_manifest(std::move(path), source);
        if (auto* failure = std::get_if<RosterFault>(&parsed))
            return *failure;
        out.push_back(std::get<ManifestFacts>(std::move(parsed)));
    }
    return {};
}

bool module_name(std::string_view value) {
    if (!safe_text(std::string(value)))
        return false;
    bool first = true;
    for (unsigned char c : value) {
        if (c == '.') {
            if (first)
                return false;
            first = true;
            continue;
        }
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (!letter && (first || c < '0' || c > '9'))
            return false;
        first = false;
    }
    return !first;
}
bool provider_archive(std::string name) {
    for (auto& c : name)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return name.starts_with('.') || name.find(".bak") != name.npos ||
           name.find(".backup") != name.npos || name.find("-backup-") != name.npos ||
           name.find(".packaged-backup-") != name.npos;
}
using RuntimeManifestRead = std::variant<RuntimeChannelManifest, RosterFault>;
RuntimeManifestRead read_channel_manifest(fs::path path) {
    constexpr auto source = Source::third_party;
    auto file = bounded_file(path, source, RosterStage::file);
    if (auto* fault = std::get_if<RosterFault>(&file))
        return *fault;
    auto parsed = toml::parse(std::string_view(std::get<std::string>(file)));
    if (!parsed) {
        auto location = parsed.error().source().begin;
        return RosterFault{RosterStage::syntax, source, {}, 0, location.line, location.column};
    }
    auto& table = parsed.table();
    auto id = table["provider_id"].value<std::string>();
    auto version = table["version"].value<std::string>();
    auto bad = [&]() -> RuntimeManifestRead {
        return RosterFault{RosterStage::declaration, source,
                           id && package_id(*id) ? *id : std::string{}};
    };
    if (!id && table.contains("provider_id"))
        return bad();
    if (!version && table.contains("version"))
        return bad();
    if (!id)
        id = path.parent_path().filename().string();
    if (!version)
        version = "0.1.0";
    if (!package_id(*id) || !safe_text(*version))
        return bad();
    RuntimeChannelManifest out{*id, std::move(*version)};
    if (table.contains("enabled") || table.contains("enabled_by_default")) {
        auto* enabled =
            table[table.contains("enabled") ? "enabled" : "enabled_by_default"].as_boolean();
        if (!enabled)
            return bad();
        out.enabled = enabled->get();
    }
    // Old packages have no declarative native channel surface. They may
    // remain installed, but cannot provide a fabricated native contract.
    if (!table.contains("native_physical"))
        return out;
    auto* native = table["native_physical"].as_table();
    if (!native || native->size() != 2)
        return bad();
    auto module = (*native)["module"].value<std::string>();
    auto* types = (*native)["endpoint_types"].as_array();
    if (!module || !module_name(*module) || !types || types->empty() || types->size() > 64)
        return bad();
    std::set<std::string> seen;
    for (auto const& node : *types) {
        auto type = node.value<std::string>();
        if (!type || !package_id(*type) || *type == "socket" || *type == "null" ||
            !seen.insert(*type).second)
            return bad();
        out.channel_types.push_back(std::move(*type));
    }
    out.native_module = std::move(*module);
    return out;
}
}
RuntimeChannelRosterResult observe_channel_provider_roster(fs::path root) {
    constexpr auto source = Source::third_party;
    bool missing = false;
    for (auto folder : {root / "channel", root / "channel/providers"}) {
        if (auto fault = directory_kind(std::move(folder), source, missing))
            return *fault;
        if (missing)
            return RuntimeChannelRoster{};
    }
    auto folder = root / "channel/providers";
    std::vector<fs::path> paths;
    auto add = [&](fs::path path) -> std::optional<RosterFault> {
        std::error_code ec;
        auto observed = fs::symlink_status(path, ec);
        if (absent(observed, ec))
            return {};
        if (ec || !fs::is_regular_file(observed))
            return RosterFault{RosterStage::file, source, {}, ec.value()};
        if (paths.size() >= 4096)
            return RosterFault{RosterStage::directory, source, {}, EFBIG};
        paths.push_back(std::move(path));
        return {};
    };
    if (auto fault = add(folder / "provider.toml"))
        return *fault;
    std::error_code ec;
    fs::directory_iterator it(folder, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        if (provider_archive(it->path().filename().string()))
            continue;
        auto status = it->symlink_status(ec);
        if (ec)
            break;
        if (fs::is_symlink(status))
            return RosterFault{RosterStage::directory, source};
        if (!fs::is_directory(status))
            continue;
        if (auto fault = add(it->path() / "provider.toml"))
            return *fault;
    }
    if (ec)
        return RosterFault{RosterStage::directory, source, {}, ec.value()};
    std::ranges::sort(paths);
    RuntimeChannelRoster result;
    std::set<std::string> ids;
    for (auto& path : paths) {
        auto parsed = read_channel_manifest(std::move(path));
        if (auto* failure = std::get_if<RosterFault>(&parsed))
            return *failure;
        auto row = std::get<RuntimeChannelManifest>(std::move(parsed));
        if (!ids.insert(row.id).second)
            return RosterFault{RosterStage::duplicate, source, std::move(row.id)};
        result.push_back(std::move(row));
    }
    return result;
}
RosterResult observe_roster(fs::path root, Snapshot preferences) {
    bool missing = false;
    if (auto fault = directory_kind(root / "plugins", Source::first_party, missing))
        return *fault;
    std::vector<ManifestFacts> manifests;
    if (!missing) {
        if (auto fault = scan(root, Source::first_party, manifests))
            return *fault;
        if (auto fault = scan(root, Source::third_party, manifests))
            return *fault;
    }
    Roster result;
    std::map<std::string, std::size_t, std::less<>> index;
    for (auto& manifest : manifests) {
        if (index.contains(manifest.id))
            return RosterFault{RosterStage::duplicate, manifest.source, manifest.id};
        RosterRow row{std::move(manifest)};
        auto& id = row.manifest.id;
        row.enabled = row.manifest.enabled_default;
        if (row.manifest.source == Source::first_party) {
            auto found = std::ranges::find(preferences.preferences, id, &Preference::id);
            if (found != preferences.preferences.end() && found->enabled) {
                row.enabled = *found->enabled;
                row.enabled_source = EnabledSource::first_party_preference;
            }
        } else {
            auto removal = observe_removal(root, id);
            if (auto* fault = std::get_if<RosterFault>(&removal))
                return *fault;
            row.removal_pending = std::get<bool>(removal);
            auto installed = std::ranges::find(preferences.bundles, id, &Bundle::id);
            if (installed != preferences.bundles.end()) {
                row.enabled = installed->enabled;
                row.enabled_source = EnabledSource::installed_preference;
            } else {
                auto retained = std::ranges::find(preferences.retained, id, &Preference::id);
                if (retained != preferences.retained.end() && retained->enabled) {
                    row.enabled = *retained->enabled;
                    row.enabled_source = EnabledSource::retained_preference;
                }
            }
        }
        index.emplace(id, result.rows.size());
        result.rows.push_back(std::move(row));
    }
    // Reuse the live dependency planner. Removed declarations are absent
    // from cold admission, just as in the previous cold graph.
    plugin_dependency::Query graph{{}, plugin_dependency::Topological{}};
    for (auto const& row : result.rows)
        if (!row.removal_pending)
            graph.nodes.push_back(
                {row.manifest.id, row.manifest.requires_plugins, row.manifest.requires_ports});
    auto planned = plugin_dependency::plan(std::move(graph));
    if (planned.code != plugin_dependency::Code::ok) {
        auto found = index.find(planned.diagnostic);
        auto source = found == index.end() ? Source{} : result.rows[found->second].manifest.source;
        return RosterFault{planned.code == plugin_dependency::Code::cycle
                               ? RosterStage::dependency_cycle
                               : RosterStage::declaration,
                           source, std::move(planned.diagnostic)};
    }
    result.dependency_order = std::move(planned.values);
    for (auto& missing : planned.missing)
        result.missing.push_back({std::move(missing.plugin), std::move(missing.dependency)});
    for (auto const& bundle : preferences.bundles) {
        auto found = index.find(bundle.id);
        if (found == index.end() ||
            result.rows[found->second].manifest.source != Source::third_party)
            result.persisted_without_manifest.push_back(bundle.id);
    }
    std::ranges::sort(result.rows, {}, [](auto const& row) { return row.manifest.id; });
    return result;
}
}
