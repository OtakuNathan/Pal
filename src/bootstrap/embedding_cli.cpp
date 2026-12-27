#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "offline_embedding.hpp"
#include "sidecar_host.hpp"
#include "runtime_root_lease.hpp"
#include "../history/embedding_start.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native embedding CLI must use explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
namespace {
namespace m = memory::embedding_resume;
namespace p = persistence;
using Json = ir::Json;

// The lexical service opens only if the actual migration owner
// requests a provider effect. A published-candidate recovery has no need
// to load it. This scope outlives the synchronous coordinator's Lease.
class EmbeddingPhysicalOwner {
    std::string root_;
    std::optional<LanguageRuntimeOptions> options_;
    std::unique_ptr<LanguagePortFactory> ports_;
    std::optional<offline_embedding::Provider> provider_;

  public:
    EmbeddingPhysicalOwner(std::string root, LanguageRuntimeOptions options)
        : root_(transfer::move(root)), options_(transfer::move(options)) {}
    m::Reply invoke(m::Request request) noexcept {
        if (request.action == m::Action::close && !provider_ && !ports_)
            return {true};
        if (!provider_) {
            if (!options_)
                return {false, "Embedding provider facet unavailable"};
            lease::access::make_rw(ports_).assign(
                make_sidecar_ports(std::exchange(options_, {}).value(), root_));
            if (!ports_)
                return {false, "Native embedding ports unavailable"};
            auto tokenizer = ports_->archive_tokenizer();
            if (!tokenizer)
                return {false, "Native embedding tokenizer unavailable"};
            provider_.emplace(root_, transfer::move(tokenizer));
        }
        return provider_->invoke(transfer::move(request));
    }
    bool close() noexcept {
        provider_.reset();
        bool joined = true;
        if (!ports_)
            return joined;
        bool retired = ports_->retire(joined);
        ports_.reset();
        return retired;
    }
};
class LazyEmbeddingFacet final : public m::Facet {
    lease::access::exclusive_access<EmbeddingPhysicalOwner> owner_;

  public:
    explicit LazyEmbeddingFacet(lease::access::exclusive_access<EmbeddingPhysicalOwner> owner)
        : owner_(transfer::move(owner)) {}
    m::Reply invoke(m::Request request) noexcept override {
        return owner_->invoke(transfer::move(request));
    }
};
int emit(std::string output, bool json, int code) {
    output += '\n';
    auto* sink = json || !code ? stdout : stderr;
    if (std::fwrite(output.data(), 1, output.size(), sink) != output.size() ||
        std::fflush(sink) == EOF)
        return 2;
    return code;
}
int fail(bool json, std::string stage, int code = 0, int system = 0,
         RuntimeLeaseCleanup cleanup = {}, int directory_cleanup = 0) {
    return emit(Json{{"status", "error"},
                     {"stage", transfer::move(stage)},
                     {"code", code},
                     {"system", system},
                     {"package_cleanup", cleanup.package},
                     {"root_cleanup", cleanup.root},
                     {"directory_cleanup", directory_cleanup},
                     {"outcome", "not_applied"}}
                    .dump(),
                json, 2);
}
struct Rendered {
    std::string text;
    int code;
};
Rendered render(m::Receipt result, bool physical_joined, RuntimeLeaseCleanup cleanup) {
    auto state = result.record.empty()
                     ? std::optional<std::string>("{}")
                     : memory::l3_inventory::detail::migration_public(result.record);
    bool ok = result.stage == m::Stage::complete && state && physical_joined && cleanup.ok();
    Json report{{"status", ok ? "ok" : "error"}, {"activation", ok ? "on_start" : "not_completed"}};
    if (!ok) {
        auto* e = &result.effects;
        wire_json::put(&report, "native_receipt",
                       {{"stage", static_cast<int>(result.stage)},
                        {"code", result.native_code},
                        {"system", result.system},
                        {"sqlite", result.sqlite},
                        {"cleanup", result.cleanup},
                        {"journal_extent", static_cast<int>(result.journal)},
                        {"recovered_guard", static_cast<int>(e->recovered_guard)},
                        {"recovered_marker", static_cast<int>(e->recovered_marker)},
                        {"snapshot", static_cast<int>(e->snapshot)},
                        {"reservation", static_cast<int>(e->reservation)},
                        {"seal", static_cast<int>(e->seal)},
                        {"publication", static_cast<int>(e->publication)},
                        {"configuration", static_cast<int>(e->configuration)},
                        {"declaration", static_cast<int>(e->declaration)}});
        wire_json::put(
            &report, "recovery",
            "Keep Pal stopped and run pal memory embedding resume; source data and configuration backup are retained");
        if (!result.error.empty())
            wire_json::put(&report, "error", std::exchange(result.error, {}));
        if (!state)
            wire_json::put(&report, "state_unavailable", true);
        if (!physical_joined)
            wire_json::put(&report, "physical_cleanup",
                           "provider or language retirement unconfirmed");
        if (!cleanup.ok())
            wire_json::put(&report, "lease_cleanup",
                           {{"package", cleanup.package}, {"root", cleanup.root}});
    }
    auto output = report.dump();
    output.pop_back();
    output += ",\"state\":" + (state ? *transfer::move(state) : "{}") + "}";
    return {transfer::move(output), ok ? 0 : 2};
}
}
int run_embedding_migration(std::string root, std::optional<std::string> patch, unsigned batch,
                            std::string interpreter, std::string import_root, bool json) {
    if (batch < 1 || batch > 10000)
        return fail(json, "batch");
    std::error_code error;
    auto directory = std::filesystem::canonical(transfer::move(root), error);
    if (error || !std::filesystem::is_regular_file(directory / "pal.sqlite3", error) || error)
        return fail(json, "root", 0, error.value());
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* refused = std::get_if<RuntimeLeaseFailure>(&acquired))
        return fail(json, "root_lock", static_cast<int>(refused->code), refused->system,
                    refused->cleanup, refused->directory_cleanup);
    auto guard = std::get<RuntimeRootLease>(transfer::move(acquired));
    auto runtime = directory.string();
    EmbeddingPhysicalOwner physical(runtime,
                                    {transfer::move(interpreter), {transfer::move(import_root)}});
    std::unique_ptr<m::Facet> facet =
        storage::try_owner<LazyEmbeddingFacet>(lease::access::make_rw(physical));
    if (!facet)
        return fail(json, "facet_allocation", 0, ENOMEM, guard.close());
    auto result = patch ? m::migrate(transfer::move(runtime), *transfer::move(patch), batch,
                                     transfer::move(facet))
                        : m::run(transfer::move(runtime), batch, transfer::move(facet));
    bool physical_joined = physical.close();
    if (!physical_joined) {
        // A synchronous physical cleanup failure is not permission to open
        // the runtime to another process while the interpreter remains live.
        // Report the actual migration evidence, then let process exit release
        // the still-held OS leases instead of advertising successful retirement.
        auto report = render(transfer::move(result), false, {});
        std::_Exit(emit(std::exchange(report.text, {}), json, report.code));
    }
    auto cleanup = guard.close();
    auto report = render(transfer::move(result), true, cleanup);
    return emit(std::exchange(report.text, {}), json, report.code);
}
}
