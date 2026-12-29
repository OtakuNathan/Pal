#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "runtime_root_lease.hpp"
#ifdef PAL_NATIVE_IDENTITY_INSPECT
#include "configuration_client.hpp"
#endif
#include "../history/l3_inventory.hpp"
#include "memory_inspection_presentation.hpp"
#ifdef PAL_NATIVE_EMBEDDING_PLAN
#include "../history/embedding_plan.hpp"
#endif
#include <cstdio>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
namespace l3 = memory::l3_inventory;
using Json = ir::Json;
int failure(bool json, std::string_view stage, int code, int system, int sqlite,
            RuntimeLeaseCleanup lease, int cleanup) {
    auto report = Json{
        {"status", "error"},
        {"stage", stage},
        {"code", code},
        {"system", system},
        {"sqlite", sqlite},
        {"cleanup", cleanup},
        {"package_cleanup", lease.package},
        {"root_cleanup",
         lease.root}}.dump();
    if (json)
        stdio::line(stdout, {report.c_str()});
    else
        stdio::line(stderr, {"pal-native memory: ", report.c_str()});
    return 2;
}

}
int inspect_memory(std::string root, std::optional<std::string> provider, bool providers, bool json,
                   std::uint32_t timeout_ms) {
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec) || ec)
        return failure(json, "root", 0, ec.value(), 0, {}, 0);
    if (!std::filesystem::is_regular_file(directory / "pal.sqlite3", ec) || ec)
        return failure(json, "database", 0, ec.value(), 0, {}, 0);
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired)) {
#ifdef PAL_NATIVE_IDENTITY_INSPECT
        if (fault->cleanup.ok() && !fault->directory_cleanup &&
            (fault->code == RuntimeLeaseCode::native_busy ||
             fault->code == RuntimeLeaseCode::legacy_busy))
            return configuration_memory_live(directory.string(), providers,
                                             transfer::move(provider), json, timeout_ms);
#else
        (void)providers;
        (void)json;
        (void)timeout_ms;
#endif
        return failure(json, "root_lock", static_cast<int>(fault->code), fault->system, 0,
                       fault->cleanup, fault->directory_cleanup);
    }
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    if (provider && *provider != "sqlite_vec_l3")
        return failure(json, "provider", 0, 0, 0, lease.close(), 0);
    config::Owner configuration((directory / "config.toml").string());
    auto config = configuration.read();
    if (config.code != config::LoadCode::loaded && config.code != config::LoadCode::missing)
        return failure(json, "configuration", static_cast<int>(config.code), 0, 0, lease.close(),
                       0);
    auto outcome = l3::inspect(directory.string(), lease.directory(), transfer::move(config).value);
    auto cleanup = lease.close();
    if (auto* fault = std::get_if<l3::Fault>(&outcome)) {
        constexpr std::string_view stages[] = {"catalogue", "binding",   "generation", "readers",
                                               "inventory", "migration", "identity",   "close"};
        return failure(json, stages[static_cast<unsigned>(fault->stage)], 0, fault->system,
                       fault->sqlite, cleanup, fault->cleanup);
    }
    if (!cleanup.ok())
        return failure(json, "lease_close", 0, 0, 0, cleanup, 0);
    auto value = std::get<l3::Snapshot>(transfer::move(outcome));
    auto state =
        Json{{"provider_id", "sqlite_vec_l3"},
             {"mounted", false},
             {"source", "offline_storage"},
             {"generation_id", std::exchange(value.generation, {})},
             {"embedding_identity",
              memory_presentation::embedding_identity(std::exchange(value.embedding_identity, {}))},
             {"inventory", memory_presentation::inventory(std::exchange(value.counts, {}))}}
            .dump(2);
    // Migration is a raw, strict JSON object projection, so exact arbitrary
    // width values never take a round trip through a native floating number.
    // Keep the established readable JSON output at the human CLI edge.
    state.resize(state.size() - 2);
    state += ",\n  \"migration\": " + value.migration + "\n}";
    std::string output = "{\n  \"status\": \"ok\",\n  \"activation\": \"on_start\",\n  \"state\": ";
    for (char c : state) {
        output += c;
        if (c == '\n')
            output += "  ";
    }
    output += "\n}\n";
    if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
        std::fflush(stdout) == EOF)
        return failure(json, "output", 0, errno, 0, {}, 0);
    return 0;
}
int inspect_embedding_migration(std::string root, std::optional<std::string> patch, bool json) {
    auto fail = [json](std::string stage, int code, int system, RuntimeLeaseCleanup cleanup,
                       int directory_cleanup) {
        auto message = Json{{"status", "error"},
                            {"stage", transfer::move(stage)},
                            {"code", code},
                            {"system", system},
                            {"package_cleanup", cleanup.package},
                            {"root_cleanup", cleanup.root},
                            {"directory_cleanup", directory_cleanup},
                            {"outcome", "not_applied"}}
                           .dump();
        stdio::line(json ? stdout : stderr, {message.c_str()});
        return 2;
    };
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_regular_file(directory / "pal.sqlite3", ec) || ec)
        return fail("root", 0, ec.value(), {}, 0);
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired))
        return fail("root_lock", static_cast<int>(fault->code), fault->system, fault->cleanup,
                    fault->directory_cleanup);
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    std::string output;
    if (patch) {
#ifdef PAL_NATIVE_EMBEDDING_PLAN
        constexpr std::size_t limit = 1024 * 1024;
        persistence::Descriptor file(::pal::native_v1::posix::open_file(
            patch->c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (!file.valid()) {
            auto error = errno;
            return fail("patch_open", 0, error, lease.close(), 0);
        }
        auto stamp = persistence::fingerprint(file.get(), 0);
        if (!stamp.failure.ok() || stamp.value.size > limit) {
            auto code = stamp.failure.ok() ? persistence::Code::overflow : stamp.failure.code;
            return fail("patch", static_cast<int>(code), stamp.failure.system, lease.close(),
                        file.close());
        }
        persistence::Bytes bytes(stamp.value.size);
        if (!persistence::read_all(file.get(), bytes)) {
            auto error = errno;
            return fail("patch_read", 0, error, lease.close(), file.close());
        }
        auto after = persistence::fingerprint(file.get(), 0);
        if (!after.failure.ok() || after.value != stamp.value)
            return fail("patch",
                        static_cast<int>(after.failure.ok() ? persistence::Code::stale
                                                            : after.failure.code),
                        after.failure.ok() ? ESTALE : after.failure.system, lease.close(),
                        file.close());
        if (auto error = file.close())
            return fail("patch_close", 0, error, lease.close(), 0);
        namespace embedding = memory::embedding_configuration;
        auto config_directory = lease.directory();
        if (!config_directory.valid())
            return fail("configuration_directory", 0, errno, lease.close(), 0);
        auto loaded = embedding::read(config_directory.get());
        if (auto* error = std::get_if<embedding::Receipt>(&loaded))
            return fail("configuration", static_cast<int>(error->stage), error->system,
                        lease.close(), error->cleanup);
        auto source = std::get<embedding::Source>(transfer::move(loaded));
        auto plan = memory::embedding_plan::prepare(std::exchange(source.text, {}),
                                                    std::string(bytes.begin(), bytes.end()));
        if (!embedding::unchanged(config_directory.get(), &source))
            return fail("configuration_changed", 0, ESTALE, lease.close(), source.file.close());
        if (auto error = source.file.close())
            return fail("configuration_close", 0, error, lease.close(), 0);
        if (auto error = config_directory.close())
            return fail("configuration_directory_close", 0, error, lease.close(), 0);
        if (auto* code = std::get_if<memory::embedding_plan::Code>(&plan))
            return fail("plan", static_cast<int>(*code), 0, lease.close(), 0);
        auto result = std::get<memory::embedding_plan::Plan>(transfer::move(plan));
        output.assign(Json{
            {"status", "ok"},
            {"activation", "not_applied"},
            {"state",
             {{"source_identity",
               memory_presentation::embedding_identity(std::exchange(result.source, {}))},
              {"target_identity",
               memory_presentation::embedding_identity(std::exchange(result.target, {}))},
              {"reembedding_required", result.reembedding},
              {"dimension_alone_establishes_compatibility", false},
              {"strategy",
               "rebuild unpublished generation, verify, then publish and update configuration"}}}}
                          .dump(2));
#else
        return fail("plan_unavailable", 0, 0, lease.close(), 0);
#endif
    } else {
        auto result = l3::migration_status(lease.directory());
        if (auto* fault = std::get_if<l3::Fault>(&result))
            return fail("migration", static_cast<int>(fault->stage), fault->system, lease.close(),
                        fault->cleanup);
        auto state = std::get<std::string>(transfer::move(result));
        output.assign("{\"status\":\"ok\",\"activation\":\"on_start\",\"state\":" + state + "}");
    }
    auto cleanup = lease.close();
    if (!cleanup.ok())
        return fail("lease_close", 0, 0, cleanup, 0);
    output += '\n';
    if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() ||
        std::fflush(stdout) == EOF)
        return fail("output", 0, errno, {}, 0);
    return 0;
}

}
