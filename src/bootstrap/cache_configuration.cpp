#include "../include/pal_native/transfer.hpp"
#include "../model/cache_configuration.hpp"
#include "../model/settings_store.hpp"
#include "runtime_root_lease.hpp"
#ifdef PAL_NATIVE_IDENTITY_INSPECT
#include "configuration_client.hpp"
#endif
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <nlohmann/json.hpp>

namespace pal::native_v1::bootstrap {
namespace {
namespace c = model::cache_configuration;
namespace s = model::settings;
using Json = nlohmann::ordered_json;
int emit(std::string value, FILE* stream, int code) {
    value += '\n';
    if (std::fwrite(value.data(), 1, value.size(), stream) != value.size() ||
        std::fflush(stream) == EOF)
        return 2;
    return code;
}
int failure(std::string_view stage, s::Reply reply, bool json, RuntimeLeaseCleanup lease,
            int system) {
    return emit(Json{{"status", "error"},
                     {"stage", stage},
                     {"storage_code", static_cast<int>(reply.code)},
                     {"sqlite_code", reply.sqlite_code},
                     {"cleanup_code", reply.cleanup_code},
                     {"extent", static_cast<int>(reply.extent)},
                     {"system", system},
                     {"package_cleanup", lease.package},
                     {"root_cleanup", lease.root}}
                    .dump(),
                json ? stdout : stderr, 2);
}
std::string timestamp() {
    auto now = std::time(nullptr);
    std::tm time{};
    char buffer[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &time) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time))
        return {};
    return buffer;
}
}
int configure_cache_reminder(std::string root, c::Patch patch, bool writing, bool json,
                             std::uint32_t timeout_ms) {
    // Distinguish an empty configure request from an intentional show.
    if (writing == patch.empty())
        return failure("input", {s::Code::invalid}, json, {}, 0);
    auto request = c::command(patch, writing ? timestamp() : std::string{});
    if (!request)
        return failure("input", {s::Code::invalid}, json, {}, 0);
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    auto database = directory / "pal.sqlite3";
    if (ec || !std::filesystem::is_regular_file(database, ec) || ec)
        return failure("runtime_database", {s::Code::unavailable}, json, {}, ec.value());
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* fault = std::get_if<RuntimeLeaseFailure>(&acquired)) {
        auto busy = fault->code == RuntimeLeaseCode::native_busy ||
                    fault->code == RuntimeLeaseCode::legacy_busy;
#ifdef PAL_NATIVE_IDENTITY_INSPECT
        if (busy && fault->cleanup.ok() && !fault->directory_cleanup)
            return configuration_cache_live(directory.string(), transfer::move(patch), json,
                                            timeout_ms);
#else
        (void)timeout_ms;
#endif
        return emit(
            Json{{"status", "error"},
                 {"stage", "offline_lease"},
                 {"storage_code", static_cast<int>(busy ? s::Code::busy : s::Code::unavailable)},
                 {"extent", static_cast<int>(s::Extent::not_applied)},
                 {"lease_code", static_cast<int>(fault->code)},
                 {"system", fault->system},
                 {"directory_cleanup", fault->directory_cleanup},
                 {"package_cleanup", fault->cleanup.package},
                 {"root_cleanup", fault->cleanup.root}}
                .dump(),
            json ? stdout : stderr, 2);
    }
    auto lease = std::get<RuntimeRootLease>(transfer::move(acquired));
    if (auto fence = lease.endpoint_migration_fence())
        return failure("endpoint_migration", {s::Code::unavailable}, json, lease.close(),
                       fence->system);
    std::optional<s::SnapshotReceipt> result;
    {
        s::Store owner;
        auto opened = owner.configure({database.string()}, !writing);
        if (!opened)
            return failure("open", transfer::move(opened), json, lease.close(), 0);
        result.emplace(owner.snapshot(*transfer::move(request)));
    }
    auto cleanup = lease.close();
    if (!result->storage)
        return failure("snapshot", transfer::move(result)->storage, json, cleanup, 0);
    if (!cleanup.ok())
        return failure("lease_cleanup", transfer::move(result)->storage, json, cleanup, 0);
    auto projected = c::complete(*transfer::move(result), writing);
    if (!projected.storage || !projected.current)
        return failure("projection", transfer::move(projected).storage, json, {}, 0);
    auto view = transfer::move(projected).current;
    // Both numeric fields contain admitted canonical positive decimal digits.
    // Serialize them directly instead of narrowing arbitrary-width values.
    return emit(
        std::string("{\"status\":\"ok\",\"activation\":\"on_start\",\"state\":{\"mode\":\"") +
            (view->mode == c::Mode::keep_alive ? "keep-alive" : "reminder") + "\",\"enabled\":" +
            (view->enabled ? "true" : "false") + ",\"lead_seconds\":" + view->lead_seconds +
            ",\"min_prefix_tokens\":" + view->min_prefix_tokens + "}}",
        stdout, 0);
}
}
