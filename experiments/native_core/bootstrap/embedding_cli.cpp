#include "physical_language_loader.hpp"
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

// The physical interpreter is only opened if the actual migration owner
// requests a provider effect. A published-candidate recovery has no need
// to load it. This scope outlives the synchronous coordinator's Lease.
class EmbeddingPhysicalOwner {
    std::string root_;
    std::optional<LanguageRuntimeOptions> options_;
    std::unique_ptr<LanguagePortFactory> ports_;
    EmbeddingScope scope_;

  public:
    EmbeddingPhysicalOwner(std::string root, LanguageRuntimeOptions options)
        : root_(std::move(root)), options_(std::move(options)) {}
    m::Reply invoke(m::Request request) noexcept {
        if (request.action == m::Action::close && !scope_.facet && !ports_)
            return {true};
        if (!scope_.facet || !scope_.retirement) {
            if (!options_)
                return {false, "Embedding provider facet unavailable"};
            auto loaded = load_physical_language_ports(std::move(*options_));
            options_.reset(); // no retry/fallback to another interpreter
            if (auto* fault = std::get_if<LanguageLoadCode>(&loaded))
                return {false, "Native physical embedding image unavailable (code=" +
                                   std::to_string(static_cast<unsigned>(*fault)) + ")"};
            ports_ = std::get<std::unique_ptr<LanguagePortFactory>>(std::move(loaded));
            scope_ = ports_->create_embedding(root_);
            if (!scope_.facet || !scope_.retirement)
                return {false, "Native physical embedding facet refused"};
        }
        return scope_.facet->invoke(std::move(request));
    }
    bool close() noexcept {
        // No interface value whose vtable belongs to the image may remain
        // after retirement. The coordinator has already returned.
        scope_.facet.reset();
        bool joined = !scope_.retirement || scope_.retirement->close();
        scope_.retirement.reset();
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
        : owner_(std::move(owner)) {}
    m::Reply invoke(m::Request request) noexcept override {
        return owner_->invoke(std::move(request));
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
                     {"stage", std::move(stage)},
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
        auto& e = result.effects;
        report["native_receipt"] = {{"stage", static_cast<int>(result.stage)},
                                    {"code", result.native_code},
                                    {"system", result.system},
                                    {"sqlite", result.sqlite},
                                    {"cleanup", result.cleanup},
                                    {"journal_extent", static_cast<int>(result.journal)},
                                    {"recovered_guard", static_cast<int>(e.recovered_guard)},
                                    {"recovered_marker", static_cast<int>(e.recovered_marker)},
                                    {"snapshot", static_cast<int>(e.snapshot)},
                                    {"reservation", static_cast<int>(e.reservation)},
                                    {"seal", static_cast<int>(e.seal)},
                                    {"publication", static_cast<int>(e.publication)},
                                    {"configuration", static_cast<int>(e.configuration)},
                                    {"declaration", static_cast<int>(e.declaration)}};
        report["recovery"] =
            "Keep Pal stopped and run pal memory embedding resume; source data and configuration backup are retained";
        if (!result.error.empty())
            report["error"] = std::move(result.error);
        if (!state)
            report["state_unavailable"] = true;
        if (!physical_joined)
            report["physical_cleanup"] = "provider or language retirement unconfirmed";
        if (!cleanup.ok())
            report["lease_cleanup"] = {{"package", cleanup.package}, {"root", cleanup.root}};
    }
    auto output = report.dump();
    output.pop_back();
    output += ",\"state\":" + (state ? std::move(*state) : "{}") + "}";
    return {std::move(output), ok ? 0 : 2};
}
}
int run_embedding_migration(std::string root, std::optional<std::string> patch, unsigned batch,
                            std::string interpreter, std::string import_root, bool json) {
    if (batch < 1 || batch > 10000)
        return fail(json, "batch");
    std::error_code error;
    auto directory = std::filesystem::canonical(std::move(root), error);
    if (error || !std::filesystem::is_regular_file(directory / "pal.sqlite3", error) || error)
        return fail(json, "root", 0, error.value());
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* refused = std::get_if<RuntimeLeaseFailure>(&acquired))
        return fail(json, "root_lock", static_cast<int>(refused->code), refused->system,
                    refused->cleanup, refused->directory_cleanup);
    auto guard = std::get<RuntimeRootLease>(std::move(acquired));
    auto runtime = directory.string();
    EmbeddingPhysicalOwner physical(runtime, {std::move(interpreter), {std::move(import_root)}});
    auto facet = std::unique_ptr<m::Facet>(
        new (std::nothrow) LazyEmbeddingFacet(lease::access::make_rw(physical)));
    if (!facet)
        return fail(json, "facet_allocation", 0, ENOMEM, guard.close());
    auto result = patch ? m::migrate(std::move(runtime), std::move(*patch), batch, std::move(facet))
                        : m::run(std::move(runtime), batch, std::move(facet));
    bool physical_joined = physical.close();
    if (!physical_joined) {
        // A synchronous physical cleanup failure is not permission to open
        // the runtime to another process while the interpreter remains live.
        // Report the actual migration evidence, then let process exit release
        // the still-held OS leases instead of advertising successful retirement.
        auto report = render(std::move(result), false, {});
        std::_Exit(emit(std::move(report.text), json, report.code));
    }
    auto cleanup = guard.close();
    auto report = render(std::move(result), true, cleanup);
    return emit(std::move(report.text), json, report.code);
}
}
