#pragma once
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
               result.structured_json && result.value.content == *result.structured_json;
    }
};
using ToolCallOutcome = std::variant<ToolCallResult, Fault, ToolTransform>;

// Resident-affine asynchronous tool execution boundary.
// submit_call must never block the FF/libuv loop; completion delivers
// exactly once on the owner loop.
using ReadToolCall = lease::access::shared_access<ir::ToolCall const>;
class ToolExecutionPort {
  public:
    virtual ir::ToolBatch frozen_tools() const noexcept = 0;
    virtual prompt::ToolGuidance guidance() const {
        return {};
    }
    virtual bool tools_enabled() const noexcept {
        return bool(frozen_tools());
    }
    virtual std::string tool_choice() const {
        return tools_enabled() ? "auto" : "none";
    }
    [[nodiscard]] virtual bool begin_turn(std::string, std::optional<channel::UserRoute> = {},
                                          channel::TaskDestinations = {}) noexcept {
        return true;
    }
    virtual std::uint64_t parallel_generation(ReadToolCall) const noexcept {
        return 0;
    }
    virtual std::size_t source_width(std::string_view) const noexcept {
        return 1;
    }
    virtual Enqueue submit_call(ToolCallRequest,
                                std::function<void(ToolCallOutcome)> finish) noexcept = 0;
    virtual void seal_batch(std::string) noexcept {}
    virtual void interrupt_turn(std::string) noexcept {}
    virtual void end_turn(std::string) noexcept {}
    // Owner-loop shutdown barrier. Completion follows every admitted physical
    // worker and callback handle; the port remains alive through completion.
    virtual void quiesce(std::function<void()> joined) noexcept {
        if (joined)
            joined();
    }
    virtual ~ToolExecutionPort() = default;
};
}
