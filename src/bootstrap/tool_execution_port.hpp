#pragma once
#include "pal_native/port.hpp"
#include "../include/pal_native/transfer.hpp"
#include "tool_transform.hpp"
#include "../prompt/tool_guidance.hpp"
#include "../history/turn_table.hpp"
#include "../channel/user_route.hpp"
#include "../execution/result_policy.hpp"
#include "pal_native/effects.hpp"
#include "pal_native/prompt_ir.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>

namespace pal::native_v1::bootstrap {
// Only sealed batches from L1 or the private side projection may invoke tools.
using GroupJob = std::function<void(std::function<void()>)>;
[[nodiscard]] bool run_tool_group(std::vector<GroupJob>, std::function<void(bool)>);
struct ToolCallRequest {
    std::string turn_id, call_id, tool_name;
    ir::Json arguments = ir::Json::object();
    std::uint64_t round_index = 0;
    CallPosition position{0, 1, 0};
    bool allow_tools = true;
    std::optional<ToolTransformResult> transform{};
    std::vector<ir::Json> following{};
    bool read_only = false;
};
// Execution facts travel beside the rendered result. Unspecified by an
// extension is distinct from an explicit no-effect completion.
enum class InvocationKind { complete, rejected, failed };
struct InvocationReceipt {
    InvocationKind kind;
    ir::Effect effect;
    std::optional<execution::Retry> retry{};
    [[nodiscard]] constexpr bool valid(bool ok) const noexcept {
        if (kind == InvocationKind::complete)
            return ok && !retry;
        if (ok || !retry)
            return false;
        return kind == InvocationKind::failed ||
               (kind == InvocationKind::rejected && effect == ir::Effect::not_started);
    }
};
enum class ToolFacetDeliveryAction : unsigned { commit = 1, abort = 2, acknowledge = 3 };
using DeliveryDone = std::function<void(bool)>;
using PhysicalDelivery = std::function<void(ToolFacetDeliveryAction, DeliveryDone)>;
// Owning domain outcome of one completed tool invocation.
// commit_delivery (when present) runs synchronously on the owner loop
// immediately after TurnTable publishes the ToolResult; returning false
// triggers exact L1 rollback via TurnTable::prepare_tool_rollback.
struct ToolCallResult {
    ir::AuthoredToolResult result;
    std::string provider_id;
    // Context the tool declared for the user's side of the conversation. It has no authority here: the Turn
    // Owner publishes it once the whole batch is recorded, and the accepted response names its source.
    std::vector<history::ToolContextBody> contexts;
    std::optional<std::string> stagnation_structured_json;
    std::optional<std::string> stagnation_text;
    std::optional<history::ToolSuccessHint> success_hint;
    bool stop_after_batch = false;
    bool finalization_required = false;
    std::function<bool()> commit_delivery;
    std::function<bool()> abort_delivery;
    std::function<bool()> acknowledge;
    std::optional<InvocationReceipt> receipt;
    // An owner can observe publication of the entire structured response.
    // A snapshot, preview, failed invocation or rolled-back append does not qualify.
    std::function<void(std::string)> full_publication{};
    PhysicalDelivery physical_delivery{};
    // Only explicitly public fields survive output clipping. Structured owner data stays private.
    struct FailureAdvice {
        std::string code, instruction;
    };
    std::optional<FailureAdvice> failure_advice{};
    std::string meta{};
    std::size_t body_bytes = std::string::npos;
    std::string echo_tag{}; // pinned by the invocation's mounted descriptor
    std::string
        echo_alias{}; // resolved by execution, independent of the model's outer call_tool name
    void settle(ToolFacetDeliveryAction action, DeliveryDone reply) const {
        auto const* local = action == ToolFacetDeliveryAction::commit  ? &commit_delivery
                            : action == ToolFacetDeliveryAction::abort ? &abort_delivery
                                                                       : &acknowledge;
        bool ok = !*local || (*local)();
        if (!physical_delivery || (!ok && action == ToolFacetDeliveryAction::commit))
            return reply(ok);
        physical_delivery(
            action, [ok, done = transfer::move(reply)](bool delivered) { done(ok && delivered); });
    }
    bool publishes_full_result() const noexcept {
        return full_publication && result.value.ok && result.value.snapshot_refs.empty() &&
               result.structured_json &&
               std::string_view(result.value.content).substr(0, body_bytes) ==
                   *result.structured_json;
    }
};
using ToolCallOutcome = std::variant<ToolCallResult, Fault, ToolTransform>;

// Resident-affine asynchronous tool execution boundary.
// submit_call must never block the FF/libuv loop; completion delivers
// exactly once on the owner loop.
using ReadToolCall = lease::access::shared_access<ir::ToolCall const>;
class ToolExecutionPort {
    using Self = ToolExecutionPort;
    struct Operations {
        ir::ToolBatch (*frozen_tools)(Self const*) noexcept;
        prompt::ToolGuidance (*guidance)(Self const*);
        bool (*begin_turn)(Self*, std::string, std::optional<channel::UserRoute>,
                           channel::TaskDestinations) noexcept;
        std::uint64_t (*parallel_generation)(Self const*, ReadToolCall) noexcept;
        std::size_t (*source_width)(Self const*, std::string_view) noexcept;
        Enqueue (*submit_call)(Self*, ToolCallRequest,
                               std::function<void(ToolCallOutcome)>) noexcept;
        void (*seal_batch)(Self*, std::string) noexcept;
        void (*interrupt_turn)(Self*, std::string) noexcept;
        void (*end_turn)(Self*, std::string) noexcept;
        // Shutdown joins all physical work before this port can retire.
        void (*quiesce)(Self*, std::function<void()>) noexcept;
        void (*destroy)(Self*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Member;
    friend struct port::Release<Self>;
    explicit ToolExecutionPort(Operations const* ops) noexcept : ops_(ops) {}
    ~ToolExecutionPort() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.frozen_tools = Box::template method<&Impl::frozen_tools>(),
                .guidance = Box::template method<&Impl::guidance>(),
                .begin_turn = Box::template method<&Impl::begin_turn>(),
                .parallel_generation = Box::template method<&Impl::parallel_generation>(),
                .source_width = Box::template method<&Impl::source_width>(),
                .submit_call = Box::template method<&Impl::submit_call>(),
                .seal_batch = Box::template method<&Impl::seal_batch>(),
                .interrupt_turn = Box::template method<&Impl::interrupt_turn>(),
                .end_turn = Box::template method<&Impl::end_turn>(),
                .quiesce = Box::template method<&Impl::quiesce>(),
                .destroy = Box::destroy};
    }

  public:
    ToolExecutionPort(ToolExecutionPort const&) = delete;
    ToolExecutionPort& operator=(ToolExecutionPort const&) = delete;
    ir::ToolBatch frozen_tools() const noexcept {
        return ops_->frozen_tools(this);
    }
    prompt::ToolGuidance guidance() const {
        return ops_->guidance(this);
    }
    bool begin_turn(std::string turn, std::optional<channel::UserRoute> route,
                    channel::TaskDestinations destinations) noexcept {
        return ops_->begin_turn(this, transfer::move(turn), transfer::move(route),
                                transfer::move(destinations));
    }
    std::uint64_t parallel_generation(ReadToolCall call) const noexcept {
        return ops_->parallel_generation(this, transfer::move(call));
    }
    std::size_t source_width(std::string_view name) const noexcept {
        return ops_->source_width(this, name);
    }
    Enqueue submit_call(ToolCallRequest request,
                        std::function<void(ToolCallOutcome)> finish) noexcept {
        return ops_->submit_call(this, transfer::move(request), transfer::move(finish));
    }
    void seal_batch(std::string turn) noexcept {
        return ops_->seal_batch(this, transfer::move(turn));
    }
    void interrupt_turn(std::string turn) noexcept {
        return ops_->interrupt_turn(this, transfer::move(turn));
    }
    void end_turn(std::string turn) noexcept {
        return ops_->end_turn(this, transfer::move(turn));
    }
    void quiesce(std::function<void()> joined) noexcept {
        return ops_->quiesce(this, transfer::move(joined));
    }
    bool tools_enabled() const noexcept {
        return bool(frozen_tools());
    }
    std::string tool_choice() const {
        return tools_enabled() ? "auto" : "none";
    }
};
}
