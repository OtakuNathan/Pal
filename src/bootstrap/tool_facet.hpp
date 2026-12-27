#pragma once
#include "../include/pal_native/transfer.hpp"
#include "plugin_control.hpp"
#include "tool_execution_port.hpp"
#include "task_event.hpp"
#include "../execution/discovery_catalog.hpp"
#include "../execution/dispatch_index.hpp"
#include "../execution/frozen_surface.hpp"
#include "../execution/search_rank.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pal::native_v1::bootstrap {

enum class ToolFacetLifecycleKind : unsigned {
    begin_turn = 1,
    seal_batch = 2,
    interrupt_turn = 3,
    end_turn = 4
};

enum class ContentPurpose { tool_output, prompt_context };

inline bool scheduling_valid(ir::Json const* row) {
    if (!row->contains("is_parallel_safe") || !(*row)["is_parallel_safe"].is_boolean() ||
        !row->contains("lifecycle_access"))
        return false;
    auto const* access = &(*row)["lifecycle_access"];
    if (*access != "shared" && *access != "exclusive" && *access != "owner_managed")
        return false;
    if (*access != "shared" && (*row)["is_parallel_safe"] == true)
        return false;
    if (row->contains("search_contract") && (*row)["search_contract"].contains("execution")) {
        auto const* meta = &(*row)["search_contract"]["execution"];
        for (auto key : {"is_parallel_safe", "lifecycle_access"})
            if (meta->contains(key) && (*meta)[key] != (*row)[key])
                return false;
    }
    return true;
}
struct ToolFacetManifest {
    std::uint64_t generation = 1;
    std::unordered_set<std::string> parallel;
    std::vector<ir::ToolDefinition> provider_tools;
    execution::SurfaceManifest surface;
    execution::Manifest dispatch;
    execution::CatalogManifest catalog;
    std::optional<execution::search::Manifest> search_rank;
    bool expose_discovery_builtins = false;
    bool inspect_registry = false;
    bool resident_management = false;
    std::vector<std::string> manageable{};
    // Startup facts only. A failed attachment leaves the operator preference
    // enabled and retains its contract for repair via manage_plugin.
    std::vector<std::string> unavailable_on_start{};
    struct Extension {
        std::string id, host, offered;
        std::vector<std::string> direct;
    };
    std::optional<Extension> extension{};
    std::unordered_map<std::string, int> manager_pids{};
    std::unordered_map<std::string, std::vector<std::string>> idle_probes{};
    struct Dormant {
        ir::ToolDefinition tool;
        std::string canonical;
    };
    std::vector<Dormant> dormant{};
    bool resident_recall = false;
    std::vector<std::string> resident_mutations{};
    struct TransformRoute {
        std::string alias, canonical;
        TransformPolicy policy;
    };
    std::vector<TransformRoute> transform_routes{};
    std::vector<PluginCommands> controls{};
    bool service_deadline = false;
    std::vector<std::string> deadline_writes{};
    bool turn_destinations = false;
    std::vector<prompt::DeveloperGuide> guides{};
    // Unbound until the role's complete dispatch table has been assembled.
    struct FollowUp {
        std::string name, use_when;
    };
    std::unordered_map<std::string, std::vector<FollowUp>> success_hints{};
    std::unordered_map<std::string, std::string> echo_tags{};
    std::unordered_map<std::string, ContentPurpose> context_purposes{};
};

struct ToolFacetInvokeRequest {
    std::string turn_id;
    std::string call_id;
    std::string alias;
    std::string canonical;
    std::string arguments_json;
    std::string mode; // "direct" or "indirect"
    std::uint64_t round_index = 0;
    std::uint64_t call_index = 0;
    std::uint64_t batch_size = 1;
    std::optional<ToolTransformResult> transform{};
    std::uint64_t generation{};
    std::string source_hints{};
};

struct ToolFacetInvokeReply {
    bool transport_ok = false;
    bool ok = false;
    std::string status; // "ok", "error", "rejected"
    std::string content;
    std::string structured_json;
    std::string provider_id;
    std::string diagnostic;
    bool stop_after_batch = false;
    bool finalization_required = false;
    std::optional<std::string> stagnation_structured_json;
    std::optional<std::string> stagnation_text;
    std::optional<std::string> delivery_token;
    std::optional<history::ToolSuccessHint> success_hint;
    std::vector<history::ToolContextBody> contexts;
    std::optional<InvocationReceipt> receipt;
    struct Capture {
        std::string id, digest;
        std::uint64_t bytes;
        std::string coverage;
    };
    std::vector<Capture> captures{};
    std::optional<ToolTransform> transform{};
    std::string refresh_provider{};
    std::string model_metadata_json{}; // Rendered after applying the inline body budget.
    bool offer_success_hints = true;
};

struct DiscoveredService {
    std::string version;
    std::vector<std::string> dependencies;
    bool controls{};
};
struct ToolBindingChange {
    std::uint64_t base, generation;
    std::string provider;
    bool attach;
    bool enabling = false;
    bool refresh = false;
    std::optional<DiscoveredService> discovered{};
};
struct ToolBindingRelease {
    std::uint64_t generation;
};
struct ToolBindingProbe {
    std::uint64_t generation;
    std::string provider;
};
struct ToolBindingIdle {
    std::uint64_t generation;
    bool idle;
};
using ToolBindingWork = std::variant<ToolBindingChange, ToolBindingRelease, ToolBindingProbe>;
struct ToolBindingReleased {
    std::uint64_t generation;
};
struct TaskBinding {
    ToolFacetManifest manifest;
    std::unique_ptr<TaskEventSource> source;
};
using ToolBindingOutcome =
    std::variant<ToolFacetManifest, ToolBindingReleased, std::string, TaskBinding, ToolBindingIdle>;

// One completion per admitted invocation. Dropping the capability without
// a receipt reports an uncertain transport failure to the original job.
template <class Result> class FacetReplyPort {
  public:
    virtual void finish(Result) noexcept = 0;
    virtual ~FacetReplyPort() = default;
};
template <class Result> using FacetReplyOwner = std::unique_ptr<FacetReplyPort<Result>>;
using ToolReplyOwner = FacetReplyOwner<ToolFacetInvokeReply>;
using DeadlineReplyOwner = FacetReplyOwner<int>;
using ControlReplyOwner = FacetReplyOwner<std::string>;

// Pure C++ language-neutral facet for optional external/Python plugin tools.
// NativeToolExecutionHost owns the frozen tool surface, dispatch index,
// discovery catalog, and async worker lane; this facet only executes physical
// language callbacks and delivery settlement.
class ToolFacet {
  public:
    virtual std::variant<ToolFacetManifest, std::string> describe() noexcept = 0;
    virtual ToolBindingOutcome bindings(ToolBindingWork) noexcept {
        return std::string("tool generation changes unavailable");
    }
    virtual void start_bindings(ToolBindingWork work,
                                FacetReplyOwner<ToolBindingOutcome> reply) noexcept {
        reply->finish(bindings(transfer::move(work)));
    }
    // A relative one-shot deadline in milliseconds. Zero disarms, negative reports failure.
    virtual int service_deadline(std::uint64_t, channel::TaskDestinations) noexcept {
        return 0;
    }
    virtual std::string control(std::uint64_t, std::string) noexcept {
        return {};
    }
    virtual void start_deadline(std::uint64_t generation, channel::TaskDestinations routes,
                                DeadlineReplyOwner reply) noexcept {
        reply->finish(service_deadline(generation, transfer::move(routes)));
    }
    virtual void start_control(std::uint64_t generation, std::string wire,
                               ControlReplyOwner reply) noexcept {
        reply->finish(control(generation, transfer::move(wire)));
    }
    virtual ToolFacetInvokeReply invoke(ToolFacetInvokeRequest) noexcept {
        return {};
    }
    virtual void start(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept {
        reply->finish(invoke(transfer::move(input)));
    }
    virtual bool lifecycle(ToolFacetLifecycleKind, std::string turn_id,
                           std::optional<channel::UserRoute> = {},
                           channel::TaskDestinations = {}) noexcept = 0;
    virtual bool asynchronous_delivery() const noexcept {
        return false;
    }
    virtual void start_delivery(std::string, ToolFacetDeliveryAction,
                                FacetReplyOwner<int> reply) noexcept {
        reply->finish(-1);
    }
    virtual bool settle_delivery(std::string, ToolFacetDeliveryAction) noexcept {
        return false;
    }
    virtual ~ToolFacet() = default;
};

class ToolFacetRetirement {
  public:
    virtual bool close() noexcept = 0;
    virtual ~ToolFacetRetirement() = default;
};

struct ToolFacetScope {
    std::unique_ptr<ToolFacet> facet;
    std::unique_ptr<ToolFacetRetirement> retirement;
    std::unique_ptr<TaskEventSource> events{}, observations{};
};

// Pure C++ native tool registration (works with zero Python interpreter).
using NativeToolHandler = std::function<ToolCallOutcome(ToolCallRequest)>;

// Preparation is resident-affine. Only the detached work value crosses to FF.
// Never capture a resident callback or a borrowed generation in a job.
using NativeToolWork = std::function<ToolCallOutcome()>;
using NativeToolPreparation = std::function<NativeToolWork(ToolCallRequest)>;
// The owner starts the operation on its loop and joins exactly one completion.
using NativeToolDone = std::function<void(ToolCallOutcome)>;
using NativeToolStart = std::function<void(ToolCallRequest, NativeToolDone)>;
using NativeOperation = std::variant<NativeToolHandler, NativeToolPreparation, NativeToolStart>;
struct NativeDiscovery {
    std::string module, name_space, family;
    execution::search::Record rank;
    ir::Json contract;
};
enum class ToolSchedule { serial, parallel, exclusive, owner_managed };
struct NativeToolSpec {
    NativeToolSpec() = delete;
    NativeToolSpec(ToolSchedule policy, ir::ToolDefinition def, std::string key,
                   std::string category, std::string brief, std::vector<std::string> keywords,
                   execution::Mode visibility, NativeOperation op)
        : schedule(policy), definition(transfer::move(def)), canonical(transfer::move(key)),
          domain(transfer::move(category)), summary(transfer::move(brief)),
          tags(transfer::move(keywords)), mode(visibility), handler(transfer::move(op)) {}
    explicit NativeToolSpec(ToolSchedule schedule) : schedule(schedule) {}
    ToolSchedule schedule;
    ir::ToolDefinition definition;
    std::string canonical;
    std::string domain;
    std::string summary;
    std::vector<std::string> tags;
    execution::Mode mode = execution::Mode::direct;
    NativeOperation handler;
    std::optional<NativeDiscovery> discovery{};
    bool requires_plugin_management = false;
};

} // namespace pal::native_v1::bootstrap
