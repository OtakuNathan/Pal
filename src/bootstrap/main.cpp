#include "../include/pal_native/stdio_line.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "checkpoint.hpp"
#include "../channel/local_endpoint.hpp"
#include "pal_native/runtime_config.hpp"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cerrno>
#include <charconv>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef PAL_NATIVE_COLD_RESTORE
namespace pal::native_v1::bootstrap {
int check_restore(std::string root, std::string descriptor_path);
}
#endif

#ifdef PAL_NATIVE_IDENTITY_INSPECT
#include "configuration_client.hpp"
#endif

#ifdef PAL_NATIVE_ENDPOINT_INSPECT
#ifdef PAL_NATIVE_DIALOGUE
#include "pal_native/endpoint_presentation.hpp"
#endif
namespace pal::native_v1::bootstrap {
int inspect_endpoints(std::string root, bool all, bool json);
int erase_endpoint(std::string root, std::string endpoint);
#ifdef PAL_NATIVE_DIALOGUE
int add_endpoint(std::string root, std::string declaration, bool initial_selection);
int check_endpoint_replacement(std::string root, std::string declaration, bool first_binding);
int replace_endpoint(std::string root, std::string declaration, bool first_binding);
#endif
}
#endif

#ifdef PAL_NATIVE_CACHE_CONFIGURATION
#include "pal_native/cache_configuration_values.hpp"
namespace pal::native_v1::bootstrap {
int configure_cache_reminder(std::string root, model::cache_configuration::Patch patch,
                             bool writing, bool json, std::uint32_t timeout_ms);
}
#endif

#ifdef PAL_NATIVE_MEMORY_INSPECT
#include "../history/memory_index_refresh.hpp"
namespace pal::native_v1::bootstrap {
int inspect_memory(std::string root, std::optional<std::string> provider, bool providers, bool json,
                   std::uint32_t timeout_ms);
int inspect_embedding_migration(std::string root, std::optional<std::string> patch, bool json);
#ifdef PAL_NATIVE_EMBEDDING_MIGRATE
int run_embedding_migration(std::string root, std::optional<std::string> patch, unsigned batch,
                            std::string interpreter, std::string import_root, bool json);
#endif
}
#endif

#ifdef PAL_NATIVE_STORAGE_INIT
namespace pal::native_v1::bootstrap {
int initialize_storage(std::string root);
int inspect_plugin_configuration(std::string root);
int inspect_plugin_roster(std::string root);
}
#endif

#ifdef PAL_NATIVE_DIALOGUE
namespace pal::native_v1::bootstrap {
int run_tools_eval(std::string, std::string, std::vector<std::string>);
int run_dialogue(std::string root, std::optional<std::string> deployment, bool socket);
#ifdef PAL_NATIVE_COMMON_TEXT
int run_common_dialogue(std::string root, std::optional<std::string> deployment,
                        channel::LocalMountMode mode, std::optional<std::string> language,
                        std::optional<std::string> installed_python,
                        std::vector<std::string> installed_paths, bool enable_tools);
#endif
}
#endif

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native bootstrap must compile without exceptions
#endif

namespace {
using namespace pal::native_v1::config;
constexpr char usage[] =
    "Usage: pal-native check-config --runtime-root <directory>\n"
    "       pal-native check-checkpoint --runtime-root <directory>\n"
#ifdef PAL_NATIVE_CACHE_CONFIGURATION
    "       pal-native core cache-reminder show --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native core cache-reminder configure --runtime-root <directory> [--mode reminder|keep-alive] [--enabled|--no-enabled] [--lead-seconds <integer>] [--min-prefix-tokens <integer>] [--json] [--timeout-seconds <seconds>]\n"
#endif
#ifdef PAL_NATIVE_MEMORY_INSPECT
    "       pal-native memory inspect [provider] --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native memory refresh-indexes [provider] [--limit <integer>] [--retry-failed] --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native memory attach|detach <provider> --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native memory swap <provider> --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native memory swap-status|swap-cancel|swap-resume <job-id> --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native memory providers --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native memory embedding status --runtime-root <directory> [--json]\n"
#ifdef PAL_NATIVE_EMBEDDING_PLAN
    "       pal-native memory embedding plan --patch-file <file> --runtime-root <directory> [--json]\n"
#ifdef PAL_NATIVE_EMBEDDING_MIGRATE
    "       pal-native memory embedding migrate --patch-file <file> --runtime-root <directory> [--batch-size <integer>] --python-executable <file> --python-import-root <directory> [--json]\n"
    "       pal-native memory embedding resume --runtime-root <directory> [--batch-size <integer>] --python-executable <file> --python-import-root <directory> [--json]\n"
#endif
#endif
#endif
#ifdef PAL_NATIVE_STORAGE_INIT
    "       pal-native init-storage --runtime-root <new-private-directory>\n"
    "       pal-native check-plugin-configuration --runtime-root <directory>\n"
    "       pal-native check-plugin-roster --runtime-root <directory>\n"
#endif
#ifdef PAL_NATIVE_COLD_RESTORE
    "       pal-native check-restore --runtime-root <directory> --manifest <descriptor.json>\n"
#endif
#ifdef PAL_NATIVE_DIALOGUE
    "       pal-native dialogue --runtime-root <directory> [--deployment <manifest.json>]\n"
    "       pal-native dialogue-socket --runtime-root <private-directory> [--deployment <manifest.json>]\n"
#ifdef PAL_NATIVE_COMMON_TEXT
#ifdef PAL_NATIVE_PHYSICAL_LANGUAGE
    "       pal-native eval-tools --runtime-root <directory> --installed-language-python <python> --installed-language-path <directory> ...\n"
    "       pal-native run --runtime-root <directory> [--deployment <manifest.json>] [--installed-language-python <python> --installed-language-path <directory> ...]\n"
#endif
    "       pal-native dialogue-resident-socket --runtime-root <private-directory> [--deployment <manifest.json>]\n"
    "       pal-native dialogue-configured-socket --runtime-root <private-directory> [--deployment <manifest.json>]"
#ifdef PAL_NATIVE_PHYSICAL_LANGUAGE
    " [--language-adapters <registry.json> | --installed-language-python <python> --installed-language-path <directory> ...]"
#endif
    "\n"
#endif
#endif
#ifdef PAL_NATIVE_IDENTITY_INSPECT
    "       pal-native identity show|refresh --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native control status --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
    "       pal-native plugins inspect --runtime-root <directory> [--json] [--timeout-seconds <seconds>]\n"
#endif
#ifdef PAL_NATIVE_ENDPOINT_INSPECT
    "       pal-native llm list --runtime-root <directory> [--all] [--json]\n"
#ifdef PAL_NATIVE_DIALOGUE
    "       pal-native llm add --declaration <row.json> --runtime-root <offline-directory> [--set-active]\n"
    "       pal-native llm check-replacement (--declaration <row.json> | --first-binding <binding.json>) --runtime-root <offline-directory>\n"
    "       pal-native llm replace (--declaration <row.json> | --first-binding <binding.json>) --runtime-root <offline-directory>\n"
    "       pal-native llm update <endpoint-id> --runtime-root <offline-directory> [--display-name <text>|--clear-display-name] [--notes <text>|--clear-notes] [--priority <integer>]\n"
#endif
    "       pal-native llm delete <endpoint-id> --runtime-root <offline-directory>\n"
#endif
    "       pal-native --help\n";
// The public inspection command reports evidence, never values from the
// configuration (URLs, names and other authored text may be sensitive).
constexpr char const* spelling(LoadCode code) noexcept {
    switch (code) {
    case LoadCode::loaded:
        return "loaded";
    case LoadCode::missing:
        return "missing";
    case LoadCode::unreadable:
        return "unreadable";
    case LoadCode::malformed:
        return "malformed";
    }
    return "unknown";
}
constexpr char const* spelling(FieldCode code) noexcept {
    switch (code) {
    case FieldCode::invalid_section:
        return "invalid_section";
    case FieldCode::invalid_value:
        return "invalid_value";
    case FieldCode::dropped_entry:
        return "dropped_entry";
    }
    return "unknown";
}

int check_config(std::string root) {
    if (root.back() != '/')
        root += '/';
    Owner configuration(root + "config.toml");
    auto result = configuration.read();
    pal::native_v1::stdio::line(stdout, {"config: ", spelling(result.code)});
    if (result.code == LoadCode::missing)
        std::puts("configuration absent; startup defaults apply");
    if (result.code == LoadCode::malformed)
        pal::native_v1::stdio::line(
            stdout, {"syntax location: ", std::to_string(static_cast<unsigned>(result.line)), ":",
                     std::to_string(static_cast<unsigned>(result.column))});
    for (auto diagnostic = result.diagnostics.cbegin(); diagnostic != result.diagnostics.cend();
         ++diagnostic)
        pal::native_v1::stdio::line(
            stdout, {"field: ", diagnostic->field.c_str(), " (", spelling(diagnostic->code), ")"});
    // This is a diagnostic, not the runtime's compatibility policy: invalid
    // settings must be visible to the caller even when defaults are available.
    return (result.code == LoadCode::loaded || result.code == LoadCode::missing) &&
                   result.diagnostics.empty()
               ? 0
               : 1;
}
}

namespace transfer = ::pal::native_v1::transfer;
int main(int argc, char** argv) {
#if defined(PAL_NATIVE_COMMON_TEXT) && defined(PAL_NATIVE_PHYSICAL_LANGUAGE)
    if (argc >= 4 && argc <= 139 &&
        (std::string_view(argv[1]) == "run" || std::string_view(argv[1]) == "eval-tools") &&
        std::string_view(argv[2]) == "--runtime-root" && argv[3][0]) {
        std::optional<std::string> deployment, installed_python;
        std::vector<std::string> installed_paths;
        bool valid = true;
        for (int index = 4; index < argc;) {
            auto option = std::string_view(argv[index]);
            if (index + 1 >= argc || !argv[index + 1][0]) {
                valid = false;
                break;
            }
            if (option == "--deployment" && !deployment)
                deployment.emplace(argv[index + 1]);
            else if (option == "--installed-language-python" && !installed_python)
                installed_python.emplace(argv[index + 1]);
            else if (option == "--installed-language-path" && installed_paths.size() < 64)
                installed_paths.emplace_back(argv[index + 1]);
            else {
                valid = false;
                break;
            }
            index += 2;
        }
        if (std::string_view(argv[1]) == "eval-tools") {
            if (!valid || deployment || !installed_python || installed_paths.empty())
                return 2;
            return pal::native_v1::bootstrap::run_tools_eval(
                argv[3], std::exchange(*installed_python, {}), transfer::move(installed_paths));
        }
        if (valid && (bool(installed_python) == !installed_paths.empty()))
            return pal::native_v1::bootstrap::run_common_dialogue(
                argv[3], transfer::move(deployment),
                pal::native_v1::channel::LocalMountMode::configured, {},
                transfer::move(installed_python), transfer::move(installed_paths), true);
        std::fputs(usage, stderr);
        return 2;
    }
#else
    // This partial bootstrap is not the full production graph. The public
    // launcher must not silently start dialogue or the old mixed host.
    if (argc > 1 && std::string_view(argv[1]) == "run") {
        std::fputs(
            "Pal native production run is unavailable in this build: the complete resident graph is not linked.\n",
            stderr);
        return 2;
    }
#endif

    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::fputs(usage, stdout);
        return 0;
    }
    if (argc == 4 && std::string_view(argv[2]) == "--runtime-root" && argv[3][0]) {
        auto command = std::string_view(argv[1]);
#ifdef PAL_NATIVE_STORAGE_INIT
        if (command == "init-storage")
            return pal::native_v1::bootstrap::initialize_storage(argv[3]);
        if (command == "check-plugin-configuration")
            return pal::native_v1::bootstrap::inspect_plugin_configuration(argv[3]);
        if (command == "check-plugin-roster")
            return pal::native_v1::bootstrap::inspect_plugin_roster(argv[3]);
#endif
        if (command == "check-config")
            return check_config(argv[3]);
        if (command == "check-checkpoint")
            return pal::native_v1::bootstrap::check_checkpoint(argv[3]);
    }
#ifdef PAL_NATIVE_COLD_RESTORE
    if (argc == 6 && std::string_view(argv[1]) == "check-restore" &&
        std::string_view(argv[2]) == "--runtime-root" && argv[3][0] &&
        std::string_view(argv[4]) == "--manifest" && argv[5][0])
        return pal::native_v1::bootstrap::check_restore(argv[3], argv[5]);
#endif
#ifdef PAL_NATIVE_COMMON_TEXT
    if (argc >= 4 && argc <= 139 &&
        (std::string_view(argv[1]) == "dialogue-resident-socket" ||
         std::string_view(argv[1]) == "dialogue-configured-socket") &&
        std::string_view(argv[2]) == "--runtime-root" && argv[3][0]) {
        auto mode = std::string_view(argv[1]) == "dialogue-configured-socket"
                        ? pal::native_v1::channel::LocalMountMode::configured
                        : pal::native_v1::channel::LocalMountMode::recovery;
        std::optional<std::string> deployment, language, installed_python;
        std::vector<std::string> installed_paths;
        bool enable_tools = false;
        bool valid = true;
        for (int index = 4; index < argc;) {
            auto option = std::string_view(argv[index]);
            if (option == "--enable-tools" && !enable_tools) {
                enable_tools = true;
                index += 1;
                continue;
            }
            if (index + 1 >= argc || !argv[index + 1][0]) {
                valid = false;
                break;
            }
            if (option == "--deployment" && !deployment)
                deployment.emplace(argv[index + 1]);
#ifdef PAL_NATIVE_PHYSICAL_LANGUAGE
            else if (option == "--language-adapters" && !language && !installed_python &&
                     installed_paths.empty() &&
                     mode == pal::native_v1::channel::LocalMountMode::configured)
                language.emplace(argv[index + 1]);
            else if (option == "--installed-language-python" && !installed_python && !language &&
                     mode == pal::native_v1::channel::LocalMountMode::configured)
                installed_python.emplace(argv[index + 1]);
            else if (option == "--installed-language-path" && !language &&
                     installed_paths.size() < 64 &&
                     mode == pal::native_v1::channel::LocalMountMode::configured)
                installed_paths.emplace_back(argv[index + 1]);
#endif
            else {
                valid = false;
                break;
            }
            index += 2;
        }
        if (valid && (bool(installed_python) == !installed_paths.empty()))
            return pal::native_v1::bootstrap::run_common_dialogue(
                argv[3], transfer::move(deployment), mode, transfer::move(language),
                transfer::move(installed_python), transfer::move(installed_paths), enable_tools);
    }
#endif
#ifdef PAL_NATIVE_DIALOGUE
    if ((argc == 4 || argc == 6) &&
        (std::string_view(argv[1]) == "dialogue" ||
         std::string_view(argv[1]) == "dialogue-socket") &&
        std::string_view(argv[2]) == "--runtime-root" && argv[3][0]) {
        auto socket = std::string_view(argv[1]) == "dialogue-socket";
        if (argc == 4)
            return pal::native_v1::bootstrap::run_dialogue(argv[3], std::nullopt, socket);
        if (std::string_view(argv[4]) == "--deployment" && argv[5][0])
            return pal::native_v1::bootstrap::run_dialogue(argv[3], std::string(argv[5]), socket);
    }
#endif
#ifdef PAL_NATIVE_IDENTITY_INSPECT
    if (argc >= 3) {
        using namespace pal::native_v1::bootstrap;
        std::optional<ConfigurationQuery> query;
        auto group = std::string_view(argv[1]), operation = std::string_view(argv[2]);
        if (group == "identity" && operation == "show")
            query.emplace(ConfigurationQuery::identity_inspect);
        else if (group == "identity" && operation == "refresh")
            query.emplace(ConfigurationQuery::identity_refresh);
        else if (group == "control" && operation == "status")
            query.emplace(ConfigurationQuery::control_inspect);
        else if (group == "plugins" && operation == "inspect")
            query.emplace(ConfigurationQuery::plugins_inspect);
        if (query) {
            std::string root;
            bool json = false, timeout_set = false, valid = true;
            std::uint32_t timeout_ms = 30000;
            for (int i = 3; i < argc && valid; ++i) {
                auto flag = std::string_view(argv[i]);
                if (flag == "--runtime-root" && root.empty() && i + 1 < argc && argv[i + 1][0])
                    root.assign(argv[++i]);
                else if (flag == "--json" && !json)
                    json = true;
                else if (flag == "--timeout-seconds" && !timeout_set && i + 1 < argc) {
                    auto* raw = argv[++i];
                    char* end = nullptr;
                    errno = 0;
                    double seconds = std::strtod(raw, &end);
                    if (errno || end == raw || *end || !std::isfinite(seconds) || seconds <= 0 ||
                        seconds > std::numeric_limits<std::uint32_t>::max() / 1000.0)
                        valid = false;
                    else {
                        timeout_ms = static_cast<std::uint32_t>(std::ceil(seconds * 1000));
                        timeout_set = true;
                    }
                } else
                    valid = false;
            }
            if (valid && !root.empty())
                return configuration_cli(transfer::move(root), *query, json, timeout_ms);
        }
    }
#endif
#ifdef PAL_NATIVE_CACHE_CONFIGURATION
    if (argc >= 4 && std::string_view(argv[1]) == "core" &&
        std::string_view(argv[2]) == "cache-reminder") {
        namespace c = pal::native_v1::model::cache_configuration;
        auto operation = std::string_view(argv[3]);
        if (operation == "show" || operation == "configure") {
            c::Patch patch;
            std::string root;
            bool valid = true, json = false, writing = operation == "configure";
            bool timeout_set = false;
            std::uint32_t timeout_ms = 30000;
            for (int i = 4; i < argc && valid; ++i) {
                auto flag = std::string_view(argv[i]);
                if (flag == "--runtime-root" && root.empty() && i + 1 < argc && argv[i + 1][0])
                    root.assign(argv[++i]);
                else if (flag == "--json" && !json)
                    json = true;
                else if (flag == "--timeout-seconds" && !timeout_set && i + 1 < argc) {
                    auto* raw = argv[++i];
                    char* end = nullptr;
                    errno = 0;
                    double seconds = std::strtod(raw, &end);
                    if (errno || end == raw || *end || !std::isfinite(seconds) || seconds <= 0 ||
                        seconds > std::numeric_limits<std::uint32_t>::max() / 1000.0)
                        valid = false;
                    else {
                        timeout_ms = static_cast<std::uint32_t>(std::ceil(seconds * 1000));
                        timeout_set = true;
                    }
                } else if (writing && flag == "--mode" && !patch.mode && i + 1 < argc) {
                    auto value = std::string_view(argv[++i]);
                    if (value == "reminder")
                        patch.mode.emplace(c::Mode::reminder);
                    else if (value == "keep-alive")
                        patch.mode.emplace(c::Mode::keep_alive);
                    else
                        valid = false;
                } else if (writing && (flag == "--enabled" || flag == "--no-enabled") &&
                           !patch.enabled)
                    patch.enabled.emplace(flag == "--enabled");
                else if (writing && flag == "--lead-seconds" && !patch.lead_seconds && i + 1 < argc)
                    patch.lead_seconds.emplace(argv[++i]);
                else if (writing && flag == "--min-prefix-tokens" && !patch.min_prefix_tokens &&
                         i + 1 < argc)
                    patch.min_prefix_tokens.emplace(argv[++i]);
                else
                    valid = false;
            }
            if (valid && !root.empty())
                return pal::native_v1::bootstrap::configure_cache_reminder(
                    transfer::move(root), transfer::move(patch), writing, json, timeout_ms);
        }
    }
#endif
#ifdef PAL_NATIVE_MEMORY_INSPECT
    if (argc >= 3 && std::string_view(argv[1]) == "memory") {
        auto operation = std::string_view(argv[2]);
        if (operation == "embedding" && argc >= 4) {
            auto action = std::string_view(argv[3]);
            bool plan = action == "plan";
            bool write = action == "migrate" || action == "resume";
            bool valid = action == "status";
#ifdef PAL_NATIVE_EMBEDDING_MIGRATE
            valid = valid || write;
#endif
#ifdef PAL_NATIVE_EMBEDDING_PLAN
            valid = valid || plan;
#endif
            std::string root, interpreter, import_root;
            std::optional<std::string> patch;
            unsigned batch = 32;
            bool json = false, batch_set = false;
            for (int i = 4; i < argc && valid; ++i) {
                auto flag = std::string_view(argv[i]);
                if (flag == "--runtime-root" && root.empty() && i + 1 < argc && argv[i + 1][0])
                    root.assign(argv[++i]);
                else if ((plan || action == "migrate") && flag == "--patch-file" && !patch &&
                         i + 1 < argc && argv[i + 1][0])
                    patch.emplace(argv[++i]);
                else if (write && flag == "--python-executable" && interpreter.empty() &&
                         i + 1 < argc && argv[i + 1][0])
                    interpreter.assign(argv[++i]);
                else if (write && flag == "--python-import-root" && import_root.empty() &&
                         i + 1 < argc && argv[i + 1][0])
                    import_root.assign(argv[++i]);
                else if (write && flag == "--batch-size" && !batch_set && i + 1 < argc) {
                    auto raw = std::string_view(argv[++i]);
                    auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), batch);
                    valid = parsed.ec == std::errc{} && parsed.ptr == raw.data() + raw.size() &&
                            batch >= 1 && batch <= 10000;
                    batch_set = true;
                } else if (flag == "--json" && !json)
                    json = true;
                else
                    valid = false;
            }
#ifdef PAL_NATIVE_EMBEDDING_MIGRATE
            if (valid && write && !root.empty() && !interpreter.empty() && !import_root.empty() &&
                (action == "migrate") == patch.has_value())
                return pal::native_v1::bootstrap::run_embedding_migration(
                    transfer::move(root), transfer::move(patch), batch, transfer::move(interpreter),
                    transfer::move(import_root), json);
#endif
            if (valid && !write && !root.empty() && plan == patch.has_value())
                return pal::native_v1::bootstrap::inspect_embedding_migration(
                    transfer::move(root), transfer::move(patch), json);
        }
        if (operation == "inspect" || operation == "providers" || operation == "refresh-indexes" ||
            operation == "attach" || operation == "detach" || operation == "swap" ||
            operation == "swap-status" ||
            (operation == "swap-cancel" || operation == "swap-resume")) {
            std::string root;
            std::optional<std::string> provider;
            pal::native_v1::memory::index_refresh::Request refresh;
            bool limit_set = false;
            bool json = false, valid = true, timeout_set = false;
            std::uint32_t timeout_ms = 30000;
            for (int i = 3; i < argc && valid; ++i) {
                auto flag = std::string_view(argv[i]);
                if (flag == "--runtime-root" && root.empty() && i + 1 < argc && argv[i + 1][0])
                    root.assign(argv[++i]);
                else if (flag == "--json" && !json)
                    json = true;
                else if (flag == "--timeout-seconds" && !timeout_set && i + 1 < argc &&
                         argv[i + 1][0]) {
                    auto* raw = argv[++i];
                    char* end = nullptr;
                    errno = 0;
                    auto value = std::strtod(raw, &end);
                    if (errno || end == raw || *end || !std::isfinite(value) || value <= 0 ||
                        value > std::numeric_limits<std::uint32_t>::max() / 1000.0)
                        valid = false;
                    else {
                        timeout_ms = static_cast<std::uint32_t>(std::ceil(value * 1000));
                        timeout_set = true;
                    }
                } else if (operation == "refresh-indexes" && flag == "--limit" && !limit_set &&
                           i + 1 < argc) {
                    auto raw = std::string_view(argv[++i]);
                    auto result =
                        std::from_chars(raw.data(), raw.data() + raw.size(), refresh.limit);
                    if (result.ec != std::errc{} || result.ptr != raw.data() + raw.size() ||
                        refresh.limit < 1 || refresh.limit > 10000)
                        valid = false;
                    limit_set = true;
                } else if (operation == "refresh-indexes" && flag == "--retry-failed" &&
                           !refresh.retry_failed)
                    refresh.retry_failed = true;
                else if ((operation == "inspect" || operation == "refresh-indexes" ||
                          operation == "attach" || operation == "detach" || operation == "swap" ||
                          operation == "swap-status" ||
                          (operation == "swap-cancel" || operation == "swap-resume")) &&
                         !provider && !flag.empty() && !flag.starts_with('-'))
                    provider.emplace(argv[i]);
                else
                    valid = false;
            }
            if (operation == "attach" || operation == "detach") {
#ifdef PAL_NATIVE_IDENTITY_INSPECT
                if (valid && !root.empty() && provider)
                    return pal::native_v1::bootstrap::configuration_memory_provider_lifecycle_live(
                        transfer::move(root),
                        {*transfer::move(provider),
                         operation == "attach"
                             ? pal::native_v1::bootstrap::ProviderLifecycleAction::attach
                             : pal::native_v1::bootstrap::ProviderLifecycleAction::detach},
                        json, timeout_ms);
#endif
                return 2;
            }
            if (operation == "swap") {
#ifdef PAL_NATIVE_IDENTITY_INSPECT
                if (valid && !root.empty() && provider)
                    return pal::native_v1::bootstrap::configuration_memory_swap_status_live(
                        transfer::move(root),
                        {{},
                         pal::native_v1::memory::l3_inventory::SwapControl::start,
                         {},
                         *transfer::move(provider)},
                        json, timeout_ms);
#endif
                return 2;
            }
            if (operation == "swap-status" ||
                (operation == "swap-cancel" || operation == "swap-resume")) {
#ifdef PAL_NATIVE_IDENTITY_INSPECT
                if (valid && !root.empty() && provider)
                    return pal::native_v1::bootstrap::configuration_memory_swap_status_live(
                        transfer::move(root),
                        {*transfer::move(provider),
                         operation == "swap-cancel"
                             ? pal::native_v1::memory::l3_inventory::SwapControl::pause
                         : operation == "swap-resume"
                             ? pal::native_v1::memory::l3_inventory::SwapControl::resume
                             : pal::native_v1::memory::l3_inventory::SwapControl::inspect},
                        json, timeout_ms);
#endif
                return 2;
            }
            if (valid && !root.empty() && operation == "refresh-indexes") {
                if (provider)
                    refresh.provider.emplace(*transfer::move(provider));
#ifdef PAL_NATIVE_IDENTITY_INSPECT
                return pal::native_v1::bootstrap::configuration_memory_refresh_live(
                    transfer::move(root), transfer::move(refresh), json, timeout_ms);
#else
                return 2;
#endif
            }
            if (valid && !root.empty())
                return pal::native_v1::bootstrap::inspect_memory(
                    transfer::move(root), transfer::move(provider), operation == "providers", json,
                    timeout_ms);
        }
    }
#endif
#ifdef PAL_NATIVE_ENDPOINT_INSPECT
    if (argc >= 3 && std::string_view(argv[1]) == "llm" && std::string_view(argv[2]) == "list") {
        std::string root;
        bool all = false, json = false, valid = true;
        for (int i = 3; i < argc && valid; ++i) {
            auto flag = std::string_view(argv[i]);
            if (flag == "--runtime-root" && root.empty() && i + 1 < argc && argv[i + 1][0])
                root.assign(argv[++i]);
            else if (flag == "--all" && !all)
                all = true;
            else if (flag == "--json" && !json)
                json = true;
            else
                valid = false;
        }
        if (valid && !root.empty())
            return pal::native_v1::bootstrap::inspect_endpoints(transfer::move(root), all, json);
    }
#ifdef PAL_NATIVE_DIALOGUE
    if (argc >= 6 && std::string_view(argv[1]) == "llm" && std::string_view(argv[2]) == "update" &&
        argv[3][0]) {
        pal::native_v1::model::endpoints::PresentationPatch patch;
        std::string root;
        bool valid = true;
        for (int i = 4; i < argc && valid; ++i) {
            auto flag = std::string_view(argv[i]);
            if (flag == "--runtime-root" && root.empty() && i + 1 < argc && argv[i + 1][0])
                root.assign(argv[++i]);
            else if (flag == "--display-name" && !patch.display_name && i + 1 < argc)
                patch.display_name.emplace(std::string(argv[++i]));
            else if (flag == "--clear-display-name" && !patch.display_name)
                patch.display_name.emplace(std::nullopt);
            else if (flag == "--notes" && !patch.notes && i + 1 < argc)
                patch.notes.emplace(std::string(argv[++i]));
            else if (flag == "--clear-notes" && !patch.notes)
                patch.notes.emplace(std::nullopt);
            else if (flag == "--priority" && !patch.priority && i + 1 < argc) {
                auto raw = std::string_view(argv[++i]);
                std::int64_t value{};
                auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), value);
                valid = parsed.ec == std::errc{} && parsed.ptr == raw.data() + raw.size();
                if (valid)
                    patch.priority.emplace(value);
            } else
                valid = false;
        }
        if (valid && !root.empty() && !patch.empty())
            return pal::native_v1::bootstrap::update_endpoint_presentation(
                transfer::move(root), argv[3], transfer::move(patch));
    }
    if (argc >= 7 && std::string_view(argv[1]) == "llm") {
        auto op = std::string_view(argv[2]);
        if (op == "add" || op == "check-replacement" || op == "replace") {
            std::string root, declaration;
            bool valid = true, initial_selection = false, first_binding = false;
            for (int i = 3; i < argc && valid; ++i) {
                auto flag = std::string_view(argv[i]);
                if (flag == "--runtime-root" && root.empty() && i + 1 < argc && argv[i + 1][0])
                    root.assign(argv[++i]);
                else if (flag == "--declaration" && declaration.empty() && i + 1 < argc &&
                         argv[i + 1][0])
                    declaration.assign(argv[++i]);
                else if (flag == "--first-binding" && op != "add" && declaration.empty() &&
                         i + 1 < argc && argv[i + 1][0]) {
                    declaration.assign(argv[++i]);
                    first_binding = true;
                } else if (flag == "--set-active" && op == "add" && !initial_selection)
                    initial_selection = true;
                else
                    valid = false;
            }
            if (valid && !root.empty() && !declaration.empty()) {
                if (op == "add")
                    return pal::native_v1::bootstrap::add_endpoint(
                        transfer::move(root), transfer::move(declaration), initial_selection);
                if (op == "replace")
                    return pal::native_v1::bootstrap::replace_endpoint(
                        transfer::move(root), transfer::move(declaration), first_binding);
                return pal::native_v1::bootstrap::check_endpoint_replacement(
                    transfer::move(root), transfer::move(declaration), first_binding);
            }
        }
    }
#endif
    if (argc == 6 && std::string_view(argv[1]) == "llm" && std::string_view(argv[2]) == "delete") {
        if (std::string_view(argv[4]) == "--runtime-root" && argv[3][0] && argv[5][0])
            return pal::native_v1::bootstrap::erase_endpoint(argv[5], argv[3]);
        if (std::string_view(argv[3]) == "--runtime-root" && argv[4][0] && argv[5][0])
            return pal::native_v1::bootstrap::erase_endpoint(argv[4], argv[5]);
    }
#endif
    std::fputs(usage, stderr);
    return 2;
}
