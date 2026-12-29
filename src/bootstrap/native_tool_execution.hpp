#pragma once
#include "pal_native/command_port.hpp"
#include "../execution/output_geometry.hpp"
#include "plugin_change.hpp"
#include <pal_native/storage/owner.hpp>
#include "plugin_membership.hpp"
#include <pal_native/replay_policy_values.hpp>
#include "../history/memory_mutation_facet.hpp"
#include "tool_execution_port.hpp"
#include "tool_facet.hpp"
#include "../history/memory_recall_facet.hpp"
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

struct uv_loop_s;

namespace pal::native_v1::bootstrap {

enum class ToolHostCode {
    ok = 0,
    invalid_manifest,
    surface_error,
    dispatch_error,
    catalog_error,
    seal_error,
    facet_error
};

struct ToolHostError {
    ToolHostCode code = ToolHostCode::invalid_manifest;
    std::string diagnostic;
};

struct RecallBinding {
    std::string provider;
    port::Owner<memory::recall::Operation> operation;
};
using BindRecall = std::function<RecallBinding()>;
using TaskEventSink = port::Command<int, port::Owner<TaskEventSource>>;
struct TaskEventPort {
    std::string plugin;
    port::Owner<TaskEventSink> sink;
};
// Only the public projection crosses the language boundary.
struct ControlTextEndpoint {
    model::replay::CatalogBinding binding;
    std::string metadata;
};
struct ControlTextMissing {};
struct ControlTextFault {
    std::string diagnostic;
};
using ControlTextResult = std::variant<ControlTextEndpoint, ControlTextMissing, ControlTextFault>;
using ControlTextDone = std::function<void(ControlTextResult)>;
using ControlTextCapture = std::function<Enqueue(std::optional<std::string>, ControlTextDone)>;
struct ControlTextAccess {
    int reader;
    std::string token;
    std::vector<model::replay::CatalogBinding> endpoints;
    bool maintenance = false;
};
using ControlTextJoin = std::function<void(std::optional<ControlTextFault>)>;
using ControlTextOpen = std::function<int(ControlTextAccess, ControlTextJoin)>;
struct ControlReviewEvidence {
    std::string generation, report, before, after;
    std::uint64_t cursor;
};
struct ControlReviewUnchanged {};
using ControlReviewReply =
    std::variant<ControlTextFault, ControlReviewUnchanged, ControlReviewEvidence>;
using ControlReviewReturn = std::function<void(ControlReviewReply)>;
using ControlReviewStart = std::function<Enqueue(std::string, ControlReviewReturn)>;
using ControlReviewSchedule =
    std::function<Enqueue(std::string, std::string, ControlReviewStart, ControlTextJoin)>;
struct ControlReviewBinding {
    std::string kind;
    ControlReviewSchedule schedule;
};
struct NativeToolHostOptions {
    [[nodiscard]] std::variant<ToolFacetManifest, std::string> describe() const noexcept;
    std::vector<NativeToolSpec> native_tools;
    port::Owner<ToolFacet> facet{};
    bool expose_discovery_builtins = false;
    std::size_t max_inline_chars = execution::default_inline_chars;
    std::string snapshot_root;
    bool expose_snapshot_reader = false;
    std::vector<std::string> installed_tool_plugins{};
    std::map<std::string, std::string> community_versions{};
    std::vector<std::string> execution_extensions{};
    std::map<std::string, std::vector<std::string>> tool_dependencies{};
    std::vector<std::string> disabled_tool_plugins{};
    std::vector<std::string> default_disabled_tool_plugins{};
    std::string preference_database{};
    TaskEventPort task_events{};
    ChannelPluginPort channel_plugins{};
    PublishPluginCommands publish_controls{};
    ResolvePluginAction resolve_action{};
    std::map<std::string, ControlTextCapture> control_captures{};
    std::map<std::string, ControlTextOpen> control_text{};
    std::map<std::string, ControlReviewBinding> control_reviews{};
    BindRecall bind_recall{};
    std::function<memory::mutation::Binding()> bind_mutation{};
};

class NativeToolExecutionHost final {
    using ToolPort = port::Member<ToolExecutionPort, NativeToolExecutionHost>;
    ToolPort execution_{this};
    struct Management;
    struct DeadlineWork {
        std::uint64_t generation;
        channel::TaskDestinations routes;
    };
    std::function<void(bool)> deadline_changed_;
    [[nodiscard]] Enqueue submit_deadline(channel::TaskDestinations,
                                          std::function<void(int)>) const noexcept;
    [[nodiscard]] Enqueue submit_control(PluginControlInput, std::string,
                                         PluginControlDone) const noexcept;
    [[nodiscard]] bool reserve_continuation() noexcept;
    void release_continuation() noexcept;
    void settle_channel_change(PluginChangeDone, ToolPluginReceipt) noexcept;
    struct Impl;
    template <class Work, class Result>
    Enqueue submit_lane(Work, std::function<void(Result)>) const noexcept;
    std::unique_ptr<Impl> impl_;
    std::unique_ptr<Management> management_;
    explicit NativeToolExecutionHost(std::unique_ptr<Impl>) noexcept;
    friend std::unique_ptr<NativeToolExecutionHost>
        storage::try_owner<NativeToolExecutionHost, std::unique_ptr<Impl>>(
            std::unique_ptr<Impl>) noexcept;
    std::optional<std::vector<std::string>> catalog_routes(std::string) const;
    void notify_deadline_write() const noexcept;
    Enqueue defer_attachment(std::string, std::function<void(ToolPluginReceipt)>) const;

  public:
    static port::Owner<ToolExecutionPort>
    publish(std::unique_ptr<NativeToolExecutionHost> host) noexcept {
        return ToolPort::take<&NativeToolExecutionHost::execution_>(transfer::move(host));
    }
    using CreateResult = std::variant<std::unique_ptr<NativeToolExecutionHost>, ToolHostError>;

    [[nodiscard]] static CreateResult create(uv_loop_s* loop,
                                             NativeToolHostOptions options) noexcept;
    ~NativeToolExecutionHost();
    using DetachedModules = std::function<std::vector<std::string>()>;
    [[nodiscard]] DetachedModules detached_modules() const;
    struct Discovery {
        std::string id;
        bool enabled, default_enabled;
        DiscoveredService service;
    };
    using DiscoverPlugins = std::function<bool(std::vector<Discovery>)>;
    [[nodiscard]] DiscoverPlugins discoverer() const;
    using AttachPlugin =
        std::function<Enqueue(std::string, std::function<void(ToolPluginReceipt)>)>;
    [[nodiscard]] AttachPlugin attacher() const;
    struct Replacement {
        std::function<bool(std::string, std::string)> reserve;
        std::function<Enqueue(std::string, std::string, ToolPluginAction, PluginChangeDone)> change;
        std::function<bool(std::string)> release;
        std::function<bool(std::string, std::string)> forget;
    };
    [[nodiscard]] Replacement replacement() const;
    using MembershipView = std::function<PluginMemberships()>;
    [[nodiscard]] MembershipView memberships() const;
    using DeadlinePort =
        std::function<Enqueue(channel::TaskDestinations, std::function<void(int)>)>;
    [[nodiscard]] DeadlinePort bind_deadline(std::function<void(bool)> changed);
    using ReviewPort =
        std::function<Enqueue(std::string, ir::Json, PluginControlDone, PluginControlDone)>;
    [[nodiscard]] ReviewPort review_port() const;
    [[nodiscard]] std::function<Enqueue(PluginControlInput, std::string, PluginControlDone)>
    control_port() const;

    NativeToolExecutionHost(NativeToolExecutionHost const&) = delete;
    NativeToolExecutionHost& operator=(NativeToolExecutionHost const&) = delete;

    // Serialized on the resident loop. A preserved instance can complete inline.
    [[nodiscard]] Enqueue manage_plugin(std::string, ToolPluginAction,
                                        std::function<void(ToolPluginReceipt)>) noexcept;
    [[nodiscard]] Enqueue submit_binding(ToolBindingWork,
                                         std::function<void(ToolBindingOutcome)>) noexcept;
    // Owner loop only. The caller stages physical callbacks by generation first.
    // A refusal leaves the current routes untouched. Retirement can run inline.
    [[nodiscard]] std::optional<ToolHostError>
    publish_routes(std::uint64_t expected, ToolFacetManifest candidate,
                   std::function<void(std::uint64_t)> retired,
                   std::optional<port::Owner<TaskEventSource>> events) noexcept;
    [[nodiscard]] std::optional<ToolHostError>
    publish_routes(std::uint64_t expected, ToolFacetManifest candidate,
                   std::function<void(std::uint64_t)> retired) noexcept {
        return publish_routes(expected, transfer::move(candidate), transfer::move(retired), {});
    }

    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] bool has_tools() const noexcept;
    [[nodiscard]] std::size_t direct_tool_count() const noexcept;
    [[nodiscard]] std::size_t indirect_tool_count() const noexcept;
    [[nodiscard]] prompt::ToolGuidance guidance() const;
    [[nodiscard]] ir::ToolBatch frozen_tools() const noexcept;
    [[nodiscard]] bool begin_turn(std::string, std::optional<channel::UserRoute>,
                                  channel::TaskDestinations) noexcept;

    void seal_batch(std::string turn_id) noexcept;
    void interrupt_turn(std::string turn_id) noexcept;
    void end_turn(std::string turn_id) noexcept;
    void quiesce(std::function<void()> joined) noexcept;
    std::uint64_t parallel_generation(ReadToolCall) const noexcept;
    std::size_t source_width(std::string_view name) const noexcept {
        return name == "read_file" ? 4 : 1;
    }
    [[nodiscard]] Enqueue submit_call(ToolCallRequest request,
                                      std::function<void(ToolCallOutcome)> finish) noexcept;
};

} // namespace pal::native_v1::bootstrap
