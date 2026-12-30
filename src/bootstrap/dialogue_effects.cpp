#include "pal_native/loop_commands.hpp"
#include "pal_native/bind_once.hpp"
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include <openssl/rand.h>
#include "dialogue_effects.hpp"
#include "tool_group_abort.hpp"
#include "../model/budget_values.hpp"
#include "../execution/tool_activity.hpp"
#include "../execution/read_window.hpp"
#include "core_events.hpp"
#include "../prompt/core_guidance.hpp"
#include "../kernel/stagnation.hpp"
#include "../model/human_prompt_debug.hpp"
#include "pal_native/static_flow.hpp"
#include "pal_native/json_values.hpp"
#include <openssl/crypto.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <new>
#include "pal_native/thread_affinity.hpp"
#include "pal_native/read_range.hpp"
#include "pal_native/variant_access.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include <uv.h>

namespace pal::native_v1::bootstrap {
struct RefreshReadJob {
    uv_loop_t* loop;
    HumanRefreshSourceAccess source;
};
struct RefreshFlowError {
    int system;
};
struct ReplyDebugJob {
    uv_loop_t* loop;
    std::string turn, text;
    model::human_debug::ReplyAcceptance acceptance;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::RefreshFlowError> {
    static auto make() noexcept {
        return pal::native_v1::bootstrap::RefreshFlowError{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::RefreshFlowError> {
    static auto make(int status) noexcept {
        return pal::native_v1::bootstrap::RefreshFlowError{status};
    }
};
template <> struct cancel_error<pal::native_v1::bootstrap::RefreshFlowError> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::bootstrap::RefreshFlowError{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::bootstrap {
namespace {
// Only the read Lease crosses to libuv's worker. Its unique host owner
// remains reserved by the exact control until the FF physical receipt.
class RefreshSourceAwaitable final
    : public flux_foundry::fast_awaitable_base<RefreshSourceAwaitable, HumanRefreshSourceRead,
                                               RefreshFlowError> {
    std::optional<RefreshReadJob> job_;
    std::optional<HumanRefreshSourceRead> result_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<RefreshSourceAwaitable*>(request->data);
        self->result_.emplace(self->job_->source->read());
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<RefreshSourceAwaitable*>(request->data);
        self->job_.reset(); // retire cross-thread authority before resuming
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag,
                                           std::exchange(self->result_, {}).value()));
        else
            self->resume(async_result_type(flux_foundry::error_tag,
                                           RefreshFlowError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<HumanRefreshSourceRead, RefreshFlowError>;
    explicit RefreshSourceAwaitable(
        flux_foundry::result_t<RefreshReadJob, RefreshFlowError> input) noexcept {
        if (input.has_value())
            job_.emplace(transfer::move(input).value());
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        uv_req_set_data(interop::uv_request(&work_), this);
        auto status = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
        if (status) {
            job_.reset();
            resume(async_result_type(flux_foundry::error_tag, RefreshFlowError{status}));
        }
        return 0;
    }
};
// This opt-in job owns only detached diagnostic values. It holds no
// history pin, channel endpoint, delivery authority, or model image.
class ReplyDebugAwaitable final
    : public flux_foundry::fast_awaitable_base<ReplyDebugAwaitable, model::PromptDebugCode,
                                               RefreshFlowError> {
    std::optional<ReplyDebugJob> job_;
    std::optional<model::PromptDebugCode> result_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<ReplyDebugAwaitable*>(request->data);
        self->result_.emplace(model::human_debug::reply(std::exchange(self->job_->turn, {}),
                                                        std::exchange(self->job_->text, {}),
                                                        self->job_->acceptance));
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<ReplyDebugAwaitable*>(request->data);
        self->job_.reset();
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag, *self->result_));
        else
            self->resume(async_result_type(flux_foundry::error_tag,
                                           RefreshFlowError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<model::PromptDebugCode, RefreshFlowError>;
    explicit ReplyDebugAwaitable(
        flux_foundry::result_t<ReplyDebugJob, RefreshFlowError> input) noexcept {
        if (input.has_value())
            job_.emplace(transfer::move(input).value());
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        uv_req_set_data(interop::uv_request(&work_), this);
        auto status = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
        if (status) {
            job_.reset();
            resume(async_result_type(flux_foundry::error_tag, RefreshFlowError{status}));
        }
        return 0;
    }
};
bool same(Lease const* a, Lease const* b) noexcept {
    return a->turn_id == b->turn_id && a->kind == b->kind && a->generation == b->generation;
}
bool same(Ticket const* a, Ticket const* b) noexcept {
    return same(&a->owner, &b->owner) && a->sequence == b->sequence;
}
Extent extent(model::Extent value) noexcept {
    switch (value) {
    case model::Extent::not_submitted:
        return Extent::not_applied;
    case model::Extent::submitted:
        return Extent::applied;
    case model::Extent::unknown:
        return Extent::uncertain;
    }
    return Extent::uncertain;
}
Fault failure(DialogueCode code, Extent effect, std::string detail) {
    auto kind = FaultKind::unavailable;
    switch (code) {
    case DialogueCode::invalid:
    case DialogueCode::history:
    case DialogueCode::prompt:
        kind = FaultKind::schema;
        break;
    case DialogueCode::stale:
        kind = FaultKind::stale;
        break;
    case DialogueCode::model:
    case DialogueCode::storage:
        kind = FaultKind::transport;
        break;
    case DialogueCode::unsupported_response:
    case DialogueCode::reference_owner:
        kind = FaultKind::unsupported;
        break;
    default:
        break;
    }
    if (detail.empty())
        detail.assign("native dialogue failure " + std::to_string(static_cast<int>(code)));
    return {kind, effect, transfer::move(detail)};
}
Fault failure(DialogueFault const* value, Extent effect) {
    if (auto* model = std::get_if<model::Failure>(&value->evidence))
        return failure(value->code, effect, model->diagnostic);
    return failure(value->code, effect, {});
}
DialogueTextDiagnostic diagnostic(DialogueFault const* value) {
    auto mapped = failure(value, Extent::uncertain);
    DialogueTextDiagnostic detached{value->code, mapped.kind, std::exchange(mapped.diagnostic, {})};
    if (auto* model = std::get_if<model::Failure>(&value->evidence)) {
        detached.model_kind.emplace(model->kind);
        detached.submission.emplace(model->extent);
        if (model->http_status)
            detached.http_status.emplace(*model->http_status);
    }
    if (auto* storage = std::get_if<persistence::Failure>(&value->evidence))
        detached.storage.emplace(*storage);
    if (auto* checkpoint = std::get_if<MemoryCheckpointAdmission>(&value->evidence)) {
        detached.checkpoint.emplace(checkpoint->code);
        detached.storage.emplace(checkpoint->storage);
        detached.history.emplace(checkpoint->history.code);
        detached.cut.emplace(checkpoint->cut);
    }
    if (auto* history = std::get_if<history::TableOutcome>(&value->evidence))
        detached.history.emplace(history->code);
    return detached;
}
DialogueTextDiagnostic invariant_diagnostic() {
    constexpr auto code = DialogueCode::invariant;
    auto mapped = failure(code, Extent::uncertain, {});
    return {code, mapped.kind, transfer::move(mapped).diagnostic};
}
TurnFaultFacts failure_facts(DialogueTextDiagnostic value) {
    return {value.domain,  value.kind,       value.model_kind, value.submission, value.http_status,
            value.storage, value.checkpoint, value.history,    value.cut};
}
DialogueCloseIntent intent(ExitKind kind) noexcept {
    if (kind == ExitKind::completed)
        return DialogueCloseIntent::completed;
    if (kind == ExitKind::interrupted)
        return DialogueCloseIntent::interrupted;
    return DialogueCloseIntent::aborted;
}
std::optional<AcceptedText> answer(ir::ResponseRef value) {
    if (!value)
        return {};
    std::size_t count = 0;
    for (auto part = value->message.parts.begin(); part != value->message.parts.end(); ++part)
        if (auto* text = std::get_if<ir::Text>(&*part)) {
            if (text->text.size() > std::numeric_limits<std::size_t>::max() - count)
                return {};
            count += text->text.size();
        }
    return AcceptedText{transfer::move(value), count};
}
TextRunResult detach_text(TextOperation operation, DialogueTurn turn) {
    TextFailure error{turn.extent};
    error.cancelled = turn.cancelled;
    error.outstanding = turn.outstanding_stream.has_value();
    if (turn.accounting_failure)
        error.accounting.emplace(*turn.accounting_failure);
    if (turn.cleanup)
        error.cleanup.emplace(diagnostic(&*turn.cleanup));
    if (turn.persistence)
        error.persistence.emplace(diagnostic(&*turn.persistence));
    const bool clean = !error.cancelled && !error.outstanding && !error.accounting &&
                       !error.cleanup && !error.persistence && turn.transient &&
                       !turn.memory_closed && !turn.history_opened && !turn.history_accepted &&
                       !turn.checkpoint;
    if (turn.failure) {
        error.primary.emplace(diagnostic(&*turn.failure));
        if (auto* receipt = std::get_if<model::HostCataloguePrepared>(&turn.failure->evidence)) {
            error.catalogue.emplace(receipt->admission.code);
            error.policy.emplace(receipt->admission.result.decision.code);
            if (receipt->prepared) {
                auto const* plan = &receipt->prepared->budget.count.plan;
                error.budget.emplace(plan->measured.code);
                // Only a valid, locally measured capacity refusal permits a smaller batch.
                if (clean && operation == TextOperation::measure &&
                    turn.extent == model::Extent::not_submitted && !turn.response && !turn.joined &&
                    turn.failure->code == DialogueCode::model && !receipt->failure &&
                    error.catalogue == model::HostCatalogCode::ok && receipt->admission.storage &&
                    error.policy == model::policy::Code::ok && plan->measured &&
                    plan->policy.count == model::budget::CountAction::local &&
                    plan->policy.admission && plan->policy.admission->compact_required)
                    return TextMeasurement{false, plan->measured.estimate};
            }
            if (receipt->failure) {
                DialogueFault model_fault{DialogueCode::model,
                                          std::exchange(receipt->failure, {}).value()};
                error.primary.emplace(diagnostic(&model_fault));
            }
        }
        return error;
    }
    if (clean && operation == TextOperation::measure && turn.measured_input && !turn.response &&
        !turn.joined && turn.extent == model::Extent::not_submitted)
        return TextMeasurement{true, *turn.measured_input};
    if (clean && operation == TextOperation::generate && !turn.measured_input && turn.response &&
        turn.joined && turn.extent == model::Extent::submitted) {
        auto const* usage = &turn.response->usage;
        auto finish = turn.response->finish_reason;
        if ((finish == ir::Finish::stop || finish == ir::Finish::length) &&
            usage->input_tokens >= 0 && usage->output_tokens >= 0 && std::isfinite(usage->cost) &&
            usage->cost >= 0) {
            // DialogueOwner has validated the part set. Return only visible text, in order.
            std::string visible;
            for (auto part = turn.response->message.parts.begin();
                 part != turn.response->message.parts.end(); ++part)
                if (auto* text = std::get_if<ir::Text>(&*part))
                    visible += text->text;
            return TextCompletion{transfer::move(visible), finish, usage->input_tokens,
                                  usage->output_tokens, usage->cost};
        }
    }
    if (!turn.cancelled && !error.cleanup && !error.persistence && !error.accounting)
        error.primary.emplace(invariant_diagnostic());
    return error;
}

}
class DialogueTextEffects::Impl {
    struct NoRecord {};
    using Boundary = std::variant<std::monostate, NoRecord, DialogueOpened, DialoguePrepared,
                                  DialogueDraft, DialogueAcceptedBatch, DialogueToolRecorded,
                                  DialogueCloseReady, DialogueTurn, DialogueNeedsCompact>;
    struct InputAllowance {
        std::size_t observation = 0, messages = 0, bytes = 0;
    };
    // Returning false keeps the frames, reply handles and snapshot ownership
    // in their original mailbox. Only the estimate survives preflight.
    struct RoundPreview final {
        void admitted(std::string) noexcept {
            invalid = true;
        } // A preview can never accept input.
        InputAllowance allowance;
        model::budget::Size size{};
        bool invalid = false;
        void measure(ir::Message message) noexcept {
            auto measured = model::budget::measure_message(
                ir::MessageView(lease::access::make_ro(std::as_const(message))));
            auto* value = std::get_if<model::budget::Size>(&measured);
            if (!value || model::budget::sum(&size, *value))
                invalid = true;
        }
        bool observe(std::string body, execution::ObservationCapture capture) noexcept {
            allowance.observation = body.size();
            ir::Message notice{};
            notice.parts.emplace_back(ir::Text{transfer::move(body)});
            if (capture) {
                allowance.observation += capture->bytes();
                for (auto part : transfer::Drain{std::exchange(capture->parts, {})})
                    notice.parts.emplace_back(ir::Text{transfer::move(part)});
            }
            measure(transfer::move(notice));
            return false;
        }
        bool publish(std::vector<std::string> messages) noexcept {
            ir::Message merged{};
            allowance.messages = messages.size();
            for (auto text : transfer::Drain{transfer::move(messages)}) {
                allowance.bytes += text.size();
                if (!merged.parts.empty())
                    merged.parts.emplace_back(ir::Text{"\n\n"});
                merged.parts.emplace_back(ir::Text{transfer::move(text)});
            }
            measure(transfer::move(merged));
            return false;
        }
    };
    struct RoundInput final {
        lease::access::exclusive_access<DialogueOwner> owner;
        DialogueTicket ticket;
        std::string prefix;
        InputAllowance allowance;
        std::optional<Fault> refusal;
        std::optional<DialogueFault> evidence;
        std::vector<std::string> admissions;
        void admitted(std::string id) noexcept {
            admissions.push_back(transfer::move(id));
        }
        RoundInput(lease::access::exclusive_access<DialogueOwner> access, DialogueTicket point,
                   std::string key, InputAllowance limit)
            : owner(transfer::move(access)), ticket(point), prefix(transfer::move(key)),
              allowance(limit) {}
        bool observe(std::string body, execution::ObservationCapture capture) noexcept {
            auto now = dialogue_timestamp();
            if (!now || body.empty() ||
                body.size() + (capture ? capture->bytes() : 0) > allowance.observation)
                return false;
            auto outcome = owner->clarify(ticket,
                                          {{prefix + "observation", transfer::move(body), *now,
                                            true, transfer::move(capture)}},
                                          *now);
            if (std::holds_alternative<DialogueFault>(outcome)) {
                evidence.emplace(std::get<DialogueFault>(transfer::move(outcome)));
                return false;
            }
            return std::get<DialogueClarified>(outcome).changed;
        }
        bool publish(std::vector<std::string> messages) noexcept {
            auto now = dialogue_timestamp();
            if (!now || messages.empty() || messages.size() > 64) {
                refusal.emplace(Fault{FaultKind::schema, Extent::not_applied,
                                      "invalid native interjection batch"});
                return false;
            }
            // New arrivals during count must wait for their own budget.
            if (messages.size() > allowance.messages)
                return false;
            auto remaining = allowance.bytes;
            for (auto text = messages.cbegin(); text != messages.cend(); ++text) {
                if (text->size() > remaining)
                    return false;
                remaining -= text->size();
            }
            std::vector<DialogueClarification> values;
            values.reserve(messages.size());
            for (auto text : transfer::Drain{transfer::move(messages)})
                values.push_back(
                    {prefix + std::to_string(values.size()), transfer::move(text), *now});
            auto outcome = owner->clarify(ticket, transfer::move(values), *transfer::move(now));
            if (auto* error = std::get_if<DialogueFault>(&outcome)) {
                refusal.emplace(failure(&*error, Extent::not_applied));
                evidence.emplace(std::get<DialogueFault>(transfer::move(outcome)));
            } else if (!std::get<DialogueClarified>(outcome).changed)
                refusal.emplace(Fault{FaultKind::stale, Extent::not_applied,
                                      "native interjection was not appended"});
            return !refusal;
        }
    };
    struct ActiveBatch {
        std::uint64_t batch_id = 0;
        ir::ResponseRef response;
        std::vector<ir::ToolCallLocator> calls;
        std::optional<MidTextRef> mid_text;
        std::size_t recorded = 0;
    };
    struct Active {
        Lease lease;
        std::string binding, message;
        Boundary boundary;
        std::optional<TextRef> text{};
        std::optional<ActiveBatch> batch{};
        std::uint64_t round_index = 0, observed_calls = 0, tool_started_ns = 0;
        bool stop_latched = false;
        bool show_activity = false;
        bool invoking_tool = false;
        std::string last_tool_name{}, last_tool_summary{};
        std::optional<channel::UserRoute> opening_route{};
        bool tools_admitted{};
        std::optional<InputAllowance> pending_input{};
    };
    struct Watch {
        uv_poll_t handle{};
        Impl* owner;
        int fd;
    };
    uv_loop_t* loop_ = nullptr;
    std::optional<ThreadAffinity> owner_thread_;
    std::unique_ptr<DialogueOwner> owner_;
    Output output_;
    port::Owner<ToolExecutionPort> tool_port_;
    TurnFailureObserver failure_observer_;
    CoreEvents events_;
    ir::Json turn_event_, tool_event_, side_event_;
    static ir::Json route_event(std::string id, channel::UserRoute route) {
        auto target = ir::Json::parse(route.reply_target, nullptr, false);
        // Non-JSON local destinations are opaque transport handles.
        if (!target.is_object())
            wire_json::replace(&target, ir::Json::object());
        return {{"turn_id", transfer::move(id)},
                {"endpoint_id", std::exchange(route.endpoint, {})},
                {"scope_key", std::exchange(route.scope, {})},
                {"channel_kind", transfer::move(route).channel},
                {"reply_target", transfer::move(target)}};
    }
    void input_admitted(std::string id) {
        if (turn_event_.is_null())
            return;
        auto reply = turn_event_["reply_target"].value("request_id", ir::Json(""));
        events_.fire("turn.input_admitted", {{"turn_id", turn_event_["turn_id"]},
                                             {"endpoint_id", turn_event_["endpoint_id"]},
                                             {"request_id", transfer::move(id)},
                                             {"reply_endpoint_id", turn_event_["endpoint_id"]},
                                             {"reply_request_id", transfer::move(reply)},
                                             {"scope_key", turn_event_["scope_key"]}});
    }
    ir::Json observed_model() const {
        if (!on_owner())
            return nullptr;
        auto result = owner_->status();
        auto* status = std::get_if<DialogueStatus>(&result);
        if (!status)
            return nullptr;
        auto facts = ir::Json::object();
        if (status->endpoint)
            wire_json::put(&facts, "endpoint_id", *status->endpoint);
        if (status->active_model)
            wire_json::put(&facts, "model_id", *status->active_model);
        if (status->effort)
            wire_json::put(&facts, "effort", *status->effort);
        if (status->context_window)
            wire_json::put(&facts, "context_window", *status->context_window);
        if (!status->usage)
            return facts;
        wire_json::put(&facts, "successful_request_count",
                       status->usage->total.successful_request_count);
        for (auto row = status->usage->by_endpoint.cbegin();
             row != status->usage->by_endpoint.cend(); ++row) {
            if (row->endpoint_id != status->endpoint)
                continue;
            wire_json::put(&facts, "latest_usage_reported", row->latest_usage_reported);
            wire_json::put(&facts, "latest_provider_response_count",
                           row->latest_provider_response_count);
            wire_json::put(&facts, "latest_input_tokens", row->latest_input_tokens);
            wire_json::put(&facts, "latest_output_tokens", row->latest_output_tokens);
            wire_json::put(&facts, "input_tokens", row->input_tokens);
            if (row->input_tokens &&
                std::ranges::find(row->reported_fields, "cached_input_tokens") !=
                    row->reported_fields.end()) {
                wire_json::put(&facts, "cached_input_tokens", row->cached_input_tokens);
                wire_json::put(&facts, "cache_hit_rate", row->cache_hit_rate);
            }
            break;
        }
        return facts;
    }
    void end_event(std::string status) {
        if (turn_event_.is_null())
            return;
        wire_json::put(&turn_event_, "status", transfer::move(status));
        events_.fire("turn.end", std::exchange(turn_event_, nullptr),
                     events_.observed() ? observed_model() : nullptr);
    }
    void tool_done(bool ok) {
        if (tool_event_.is_null())
            return;
        wire_json::put(&tool_event_, "ok", ok);
        if (!ok)
            events_.fire("turn.tool_call_failed", tool_event_);
        events_.fire("turn.tool_call_after", std::exchange(tool_event_, nullptr));
    }
    turn_guard::Guard stagnation_{turn_guard::Policy{}};
    std::optional<DialogueTextRecipe> recipe_;
    std::optional<Active> active_;
    std::optional<Effect> pending_;
    // ToolHost joins all admitted deliveries before this owner is retired.
    // Only the original resident loop consumes the completion capability.
    LoopCommands<Impl> deliveries_{lease::access::make_rw(*this)};
    std::optional<ToolCallResult> delivering_;
    std::optional<Reply::Result> debug_reply_; // owned result of the reserved Reply effect
    std::optional<DialogueWait> waiting_;
    std::optional<IdentityPromptWait> identity_wait_;
    AutoProfilePort auto_profile_;
    std::optional<DialogueActiveCompact> compact_stage_receipt_;
    bool auto_cancelled_ = false;
    struct Side {
        std::string binding, message;
        DialogueSideDone done;
        std::optional<Fault> stop_failure{};
        bool private_output = false;
        std::string tool_scope{};
        std::optional<DialogueTurn> batch{};
        std::vector<ir::AuthoredToolResult> results{};
        std::uint64_t round = 0, sequence = 0;
        bool cancelled = false;
    };
    std::optional<Side> side_;
    std::optional<DialogueWait> side_wait_;
    bool side_watch_failed_ = false;
    struct ToolCaptureWatch {
        model::ModelAsyncTicket ticket;
        int fd;
        TextCaptureDone done;
    };
    std::optional<ToolCaptureWatch> tool_capture_;
    struct PaidCancelWatch {
        model::ModelAsyncTicket ticket;
        int fd;
        std::function<void(std::optional<model::PaidHeartbeatCancelReceipt>)> done;
    };
    std::optional<PaidCancelWatch> paid_cancel_;
    CatalogueControlDone catalogue_done_;
    std::function<void()> catalogue_join_;
    std::array<std::unique_ptr<Watch>, 8> watches_;
    std::uint64_t last_sequence_ = 0, catalogue_generation_ = 0;
    bool poisoned_ = false, selection_absent_ = false;
    std::optional<DialogueCode> unresolved_control_;

    bool on_owner() const noexcept {
        return owner_ && owner_thread_ && owner_thread_->here();
    }
    template <class Op> void complete(Terminal<Op> value) {
        auto request = std::get<Request<Op>>(std::exchange(pending_, {}).value());
        request.finish(transfer::move(value));
    }
    void diagnose(DialogueFault const* value) {
        output_.sink->diagnose(diagnostic(value));
    }
    Point point(DialoguePersistencePoint value) {
        if (auto* fault = std::get_if<DialogueFault>(&value)) {
            diagnose(fault);
            return {Persistence::degraded};
        }
        // A queued round receipt is not a joined durable checkpoint.
        if (std::holds_alternative<DialogueRoundQueued>(value))
            return {Persistence::degraded};
        return {Persistence::saved};
    }
    void settle_sink(ExitKind kind, MemoryStatus memory, ClosePoint checkpoint,
                     std::optional<CloseDiagnostic> diagnostic,
                     std::optional<DialogueTurn> terminal) {
        if (active_ && failure_observer_ &&
            (kind == ExitKind::aborted || diagnostic ||
             (terminal && ((!terminal->cancelled && terminal->failure) || terminal->cleanup ||
                           terminal->persistence)))) {
            TurnFailureEvidence evidence{memory, checkpoint, {}, {}, {}, {}, {}, false};
            if (terminal) {
                evidence.submission.emplace(terminal->extent);
                evidence.history_accepted = terminal->history_accepted;
                if (terminal->failure && !terminal->cancelled)
                    evidence.primary.emplace(
                        failure_facts(bootstrap::diagnostic(&*terminal->failure)));
                if (terminal->cleanup)
                    evidence.cleanup.emplace(
                        failure_facts(bootstrap::diagnostic(&*terminal->cleanup)));
                if (terminal->persistence)
                    evidence.persistence.emplace(
                        failure_facts(bootstrap::diagnostic(&*terminal->persistence)));
            }
            if (diagnostic)
                evidence.close_fault.emplace(diagnostic->kind);
            failure_observer_(transfer::move(evidence));
        }
        end_event(
            kind == ExitKind::interrupted ? "interrupted"
            : kind == ExitKind::completed && !diagnostic &&
                    !(terminal && (terminal->failure || terminal->cleanup || terminal->persistence))
                ? "success"
                : "failed");
        if (active_)
            output_.sink->settled({active_->binding, active_->message, kind, memory, checkpoint,
                                   transfer::move(diagnostic), transfer::move(terminal)});
    }
    void fault_pending(Fault value) {
        if (group_)
            return abort_group(transfer::move(value));
        tool_done(false);
        if (!pending_)
            return;
        auto request = std::exchange(pending_, {}).value();
        std::visit(ff_static::bind_once(
                       [this](auto held, auto call) {
                           auto value = transfer::move(held);
                           using Op = std::decay_t<decltype(call.input)>;
                           if constexpr (std::is_same_v<Op, CloseTurn>) {
                               auto diagnostic = CloseDiagnostic{value.kind, value.diagnostic};
                               settle_sink(call.input.kind, MemoryStatus::unconfirmed,
                                           ClosePoint::unconfirmed, diagnostic, {});
                               call.finish(CloseReceipt{CloseUnconfirmed{value.diagnostic},
                                                        ClosePoint::unconfirmed,
                                                        transfer::move(diagnostic)});
                           } else
                               call.finish(transfer::move(value));
                       },
                       transfer::move(value)),
                   transfer::move(request));
    }
    void finish_catalogue(DialogueControlPublication publication) {
        lease::access::make_rw(catalogue_done_).assign(CatalogueControlDone{});
        auto change = std::exchange(publication.recipe, {});
        std::optional<DialogueCode> publication_failure;
        if (publication.catalogue_generation) {
            if (catalogue_generation_ == std::numeric_limits<std::uint64_t>::max() ||
                *publication.catalogue_generation != catalogue_generation_ + 1)
                publication_failure.emplace(DialogueCode::invariant);
            else
                catalogue_generation_ = *publication.catalogue_generation;
        }
        if (auto* recipe = std::get_if<DialogueTextRecipe>(&change);
            recipe && recipe->policy.generation != catalogue_generation_)
            publication_failure.emplace(DialogueCode::invariant);
        if (publication_failure)
            change.emplace<UnresolvedDialogueRecipe>(*publication_failure);
        if (std::holds_alternative<DialogueTextRecipe>(change)) {
            recipe_.emplace(std::get<DialogueTextRecipe>(transfer::move(change)));
            if (tool_port_) {
                if (auto tools = tool_port_->frozen_tools()) {
                    lease::access::make_rw(recipe_->frozen_tools).assign(transfer::move(tools));
                    recipe_->tools_enabled = true;
                    recipe_->surface.policy.tool_choice.assign("auto");
                }
            }
            selection_absent_ = false;
        } else if (!std::holds_alternative<KeepDialogueRecipe>(change)) {
            recipe_.reset();
            selection_absent_ = std::holds_alternative<NoSelectedDialogueRecipe>(change);
            if (auto* unresolved = std::get_if<UnresolvedDialogueRecipe>(&change))
                unresolved_control_.emplace(unresolved->code);
        }
        if (!publication_failure && events_.observed())
            events_.model_changed(observed_model());
        if (publication.settled)
            publication.settled(publication_failure);
        if (catalogue_join_) {
            auto joined = std::exchange(catalogue_join_, {});
            joined();
        }
    }
    void control_result(CatalogueControlResult outcome) {
        bool failed = std::holds_alternative<Fault>(outcome);
        auto next = catalogue_done_(transfer::move(outcome), owner_->epoch());
        if (std::holds_alternative<ResidentControlWork>(next)) {
            if (failed) {
                poisoned_ = true;
                return finish_catalogue({DropDialogueRecipe{}, {}});
            }
            return run_control(std::get<ResidentControlWork>(transfer::move(next)));
        }
        finish_catalogue(std::get<DialogueControlPublication>(transfer::move(next)));
    }
    void io_fault(int status) {
        poisoned_ = true;
        Fault fault{FaultKind::transport, Extent::uncertain,
                    "native dialogue receipt watch: " + std::to_string(status)};
        if (catalogue_done_)
            return control_result(transfer::move(fault));
        fault_pending(transfer::move(fault));
    }
    void finish_side(DialogueSideReceipt result) {
        auto side = std::exchange(side_, {});
        if (!side)
            return;
        side_wait_.reset();
        if (!side->tool_scope.empty())
            tool_port_->end_turn(side->tool_scope);
        if (side->stop_failure)
            result.emplace<Fault>(std::exchange(side->stop_failure, {}).value());
        if (!side->private_output && !side_event_.is_null()) {
            auto* step = std::get_if<DialogueStep>(&result);
            auto* terminal = step ? std::get_if<DialogueTurn>(step) : nullptr;
            wire_json::put(&side_event_, "status",
                           terminal && terminal->cancelled ? "interrupted"
                           : terminal && !terminal->failure && !terminal->cleanup &&
                                   !terminal->persistence
                               ? "success"
                               : "failed");
            events_.fire("turn.end", std::exchange(side_event_, nullptr));
        }
        side->done(transfer::move(result));
        if (catalogue_join_) {
            auto joined = std::exchange(catalogue_join_, {});
            joined();
        }
    }
    void finish_paid_cancel(std::optional<model::PaidHeartbeatCancelReceipt> receipt) {
        auto pending = std::exchange(paid_cancel_, {});
        if (!pending)
            return;
        if (!receipt)
            poisoned_ = true;
        pending->done(transfer::move(receipt));
    }
    void consume_paid_cancel() {
        if (!paid_cancel_)
            return;
        auto taken = owner_->take_paid_cancel(paid_cancel_->ticket);
        if (!taken.status)
            return finish_paid_cancel({});
        if (!taken.receipt)
            return watch_fd(paid_cancel_->fd);
        finish_paid_cancel(transfer::move(taken).receipt);
    }
    void finish_tool_capture(std::optional<model::HostTextEndpointReceipt> result) {
        auto capture = std::exchange(tool_capture_, {});
        if (!result) {
            poisoned_ = true;
            return capture->done(Fault{FaultKind::transport, Extent::not_applied,
                                       "Tool endpoint receipt unavailable."});
        }
        capture->done(*transfer::move(result));
    }
    void watch_failed(int fd, int status) {
        if (tool_capture_ && tool_capture_->fd == fd)
            return finish_tool_capture({});
        if (paid_cancel_ && paid_cancel_->fd == fd)
            return finish_paid_cancel({});
        if (side_wait_ && side_wait_->fd == fd) {
            // No fabricated join. A failed receipt watch leaves the domain
            // logically unresolved and its producer joins during owner retirement.
            side_watch_failed_ = true;
            poisoned_ = true;
            (void)owner_->stop(side_wait_->ticket);
            return finish_side(Fault{FaultKind::transport, Extent::uncertain,
                                     "native side receipt watch: " + std::to_string(status)});
        }
        if (identity_wait_ && identity_wait_->fd == fd) {
            auto wait = std::exchange(identity_wait_, {});
            return profile_wake(IdentityPromptWake{*wait, status});
        }
        io_fault(status);
    }
    void close_side_batch(std::optional<Fault> failure) {
        auto turn = std::exchange(side_->batch, {});
        auto ticket = *turn->side_batch;
        if (!side_->tool_scope.empty())
            tool_port_->seal_batch(side_->tool_scope);
        ++side_->round;
        auto step = owner_->resume_side(ticket, std::exchange(side_->results, {}),
                                        bool(failure) || side_->cancelled);
        if (failure)
            return finish_side(*transfer::move(failure));
        consume_side(transfer::move(step));
    }
    void submit_side_read() {
        if (side_->cancelled)
            return close_side_batch({});
        auto* turn = &*side_->batch;
        const auto index = side_->results.size();
        if (index == turn->side_calls.size())
            return close_side_batch({});
        const auto* call = &std::get<ir::ToolCall>(
            turn->response->message.parts[turn->side_calls[index].part_index]);
        ToolCallRequest request{
            side_->tool_scope, call->call_id, call->name,
            call->arguments,   side_->round,  {index, turn->side_calls.size(), side_->sequence++}};
        request.read_only = true;
        auto admitted =
            tool_port_->submit_call(transfer::move(request), [this](ToolCallOutcome outcome) {
                if (std::holds_alternative<Fault>(outcome))
                    return close_side_batch(std::get<Fault>(transfer::move(outcome)));
                auto* result = std::get_if<ToolCallResult>(&outcome);
                if (!result)
                    return close_side_batch(Fault{FaultKind::schema, Extent::not_applied,
                                                  "side read cannot delegate a transform"});
                // Only the text belongs to the ephemeral projection. Discard delivery
                // custody so this read never gives the main turn permission to edit.
                auto value = std::exchange(result->result, {});
                value.context_delivery_json.reset();
                value.value.context_delivery.reset();
                if (!value.value.snapshot_refs.empty()) {
                    value.value.snapshot_refs.clear();
                    auto marker = value.value.content.rfind("\n[spilled snapshot_id=");
                    if (marker != std::string::npos)
                        value.value.content.resize(marker);
                    value.value.content += "\n[Side preview only. Request a smaller range.]";
                }
                result->settle(ToolFacetDeliveryAction::abort,
                               ff_static::bind_once(
                                   [this](auto value, bool ok) {
                                       if (!ok)
                                           return close_side_batch(
                                               Fault{FaultKind::transport, Extent::uncertain,
                                                     "side read cleanup failed"});
                                       side_->results.push_back(transfer::move(value));
                                       submit_side_read();
                                   },
                                   transfer::move(value)));
            });
        if (admitted != Enqueue::queued)
            return close_side_batch(
                Fault{FaultKind::unavailable, Extent::not_applied, "side read admission refused"});
    }
    void consume_side(DialogueStep step) {
        if (auto* turn = std::get_if<DialogueTurn>(&step); turn && turn->side_batch) {
            if (turn->failure || !turn->response || !side_ || side_->private_output ||
                !tool_port_) {
                (void)owner_->resume_side(*turn->side_batch, {}, true);
                if (turn->failure)
                    return finish_side(transfer::move(step));
                return finish_side(
                    Fault{FaultKind::unavailable, Extent::not_applied, "missing side read port"});
            }
            side_->batch.emplace(std::get<DialogueTurn>(transfer::move(step)));
            std::string body;
            for (auto part = side_->batch->response->message.parts.begin();
                 part != side_->batch->response->message.parts.end(); ++part)
                if (auto* text = std::get_if<ir::Text>(&*part))
                    body += text->text;
            if (!body.empty() && !output_.sink->finish_tool_message(
                                     {side_->binding, side_->message, transfer::move(body)}))
                return close_side_batch(Fault{FaultKind::outbox_rejected, Extent::not_applied,
                                              "side tool message presentation rejected"});
            if (side_->tool_scope.empty()) {
                auto scope = "btw:" + side_->message;
                if (!tool_port_->begin_turn(scope, {}, {}))
                    return close_side_batch(Fault{FaultKind::unavailable, Extent::not_applied,
                                                  "side read scope refused"});
                side_->tool_scope.assign(transfer::move(scope));
            }
            return submit_side_read();
        }
        if (auto* wait = std::get_if<DialogueWait>(&step)) {
            if (!side_)
                return;
            if (wait->delta) {
                if (!side_->private_output)
                    output_.sink->preview(
                        {side_->binding, side_->message, std::exchange(wait->delta->text, {})});
                wait->delta.reset();
            }
            side_wait_.emplace(std::get<DialogueWait>(transfer::move(step)));
            if ((waiting_ && waiting_->fd == side_wait_->fd) ||
                (identity_wait_ && identity_wait_->fd == side_wait_->fd))
                return watch_failed(side_wait_->fd, UV_EBUSY);
            return watch_fd(side_wait_->fd);
        }
        finish_side(transfer::move(step));
    }
    void watch(DialogueWait wait) {
        waiting_.emplace(transfer::move(wait));
        if (side_wait_ && side_wait_->fd == waiting_->fd)
            return io_fault(UV_EBUSY);
        watch_fd(waiting_->fd);
    }
    void watch_fd(int fd) {
        auto existing = read_range::first(watches_.begin(), watches_.end(), [fd](auto const* item) {
            return *item && (*item)->fd == fd;
        });
        if (existing == watches_.end()) {
            existing = read_range::first(watches_.begin(), watches_.end(),
                                         [](auto const* item) { return !*item; });
            if (existing == watches_.end())
                return watch_failed(fd, UV_ENOSPC);
            lease::access::make_rw(*existing).assign(storage::try_owner<Watch>());
            if (!*existing)
                return watch_failed(fd, UV_ENOMEM);
            auto* slot = existing->get();
            slot->owner = this;
            slot->fd = fd;
            int status = uv_poll_init(loop_, &slot->handle, fd);
            if (status) {
                existing->reset();
                return watch_failed(fd, status);
            }
            uv_handle_set_data(interop::uv_handle(&slot->handle), slot);
        }
        auto status = uv_poll_start(
            &(*existing)->handle, UV_READABLE, [](uv_poll_t* handle, int status, int) {
                auto* watch = static_cast<Watch*>(handle->data);
                auto* self = &*watch->owner;
                const auto fd = watch->fd;
                if (auto stopped = uv_poll_stop(handle); stopped)
                    return self->watch_failed(fd, stopped);
                if (status)
                    return self->watch_failed(fd, status);
                if (self->tool_capture_ && self->tool_capture_->fd == fd) {
                    auto taken = self->owner_->take_tool_capture(self->tool_capture_->ticket);
                    if (!taken.status)
                        return self->finish_tool_capture({});
                    if (!taken.receipt)
                        return self->watch_fd(fd);
                    return self->finish_tool_capture(transfer::move(taken).receipt);
                }
                if (self->paid_cancel_ && self->paid_cancel_->fd == fd)
                    return self->consume_paid_cancel();
                if (self->identity_wait_ && self->identity_wait_->fd == fd) {
                    auto wait = std::exchange(self->identity_wait_, {});
                    return self->profile_wake(IdentityPromptWake{*wait});
                }
                if (self->side_wait_ && self->side_wait_->fd == fd) {
                    auto wait = std::exchange(self->side_wait_, {});
                    return self->consume_side(self->owner_->advance(wait->ticket));
                }
                if (!self->waiting_ || self->waiting_->fd != fd)
                    return self->watch_failed(fd, UV_EINVAL);
                auto ticket = self->waiting_->ticket;
                self->waiting_.reset();
                self->consume(self->owner_->advance(ticket));
            });
        if (status)
            watch_failed(fd, status);
    }
    Fault report_failure(DialogueTextDiagnostic report, Extent effect) {
        Fault error{report.kind, effect, report.diagnostic};
        output_.sink->diagnose(transfer::move(report));
        return error;
    }
    template <class T> Fault boundary_failure(T const* value, Extent effect) {
        if constexpr (std::is_same_v<T, DialogueCloseReady> || std::is_same_v<T, DialogueTurn>) {
            if (value->cancelled)
                return {FaultKind::cancelled, effect, "interrupted at native boundary"};
            if (value->failure)
                return report_failure(diagnostic(&*value->failure), effect);
            if (value->cleanup)
                return report_failure(diagnostic(&*value->cleanup), effect);
        } else if constexpr (std::is_same_v<T, DialogueFault>)
            return report_failure(diagnostic(value), effect);
        return {FaultKind::unavailable, Extent::uncertain, "unexpected native dialogue receipt"};
    }
    Fault stopped_or_failed(DialogueStep const* step, Extent effect) {
        return transfer::inspect(
            step, [this, effect](auto const* value) { return boundary_failure(value, effect); });
    }
    Fault save_failure(DialogueStep step, Extent effect) {
        // Keep close evidence on its surviving boundary, then report from that owner.
        return std::visit(
            [this, effect](auto value) {
                using T = decltype(value);
                if constexpr (std::is_constructible_v<Boundary, T>) {
                    active_->boundary.emplace<T>(transfer::move(value));
                    return boundary_failure(&std::get<T>(active_->boundary), effect);
                } else if constexpr (std::is_same_v<T, DialogueFault>) {
                    diagnose(&value);
                    const auto code = value.code;
                    if (std::holds_alternative<model::Failure>(value.evidence))
                        return failure(
                            code, effect,
                            std::get<model::Failure>(transfer::move(value).evidence).diagnostic);
                    return failure(code, effect, {});
                } else
                    return Fault{FaultKind::unavailable, Extent::uncertain,
                                 "unexpected native dialogue receipt"};
            },
            transfer::move(step));
    }
    template <class Op> void fail_step(DialogueStep step, Extent effect) {
        auto error = save_failure(transfer::move(step), effect);
        complete<Op>(transfer::move(error));
    }
    void closed(DialogueTurn value) {
        auto memory = value.memory_closed || !value.history_opened
                          ? decltype(CloseReceipt::memory){MemoryClosed{}}
                          : decltype(CloseReceipt::memory){
                                CloseUnconfirmed{"native history closure not confirmed"}};
        auto persisted = value.checkpoint      ? ClosePoint::saved
                         : value.persistence   ? ClosePoint::degraded
                         : value.memory_closed ? ClosePoint::unconfirmed
                                               : ClosePoint::not_attempted;
        std::optional<CloseDiagnostic> diagnostic;
        if (value.cleanup || value.persistence) {
            auto error = value.cleanup ? *value.cleanup : *value.persistence;
            auto mapped = failure(&error, Extent::uncertain);
            diagnostic.emplace(CloseDiagnostic{mapped.kind, mapped.diagnostic});
            diagnose(&error);
        }
        auto closed_memory = value.memory_closed || !value.history_opened;
        auto turn_id = active_ ? active_->lease.turn_id : std::string{};
        settle_sink(std::get<Request<CloseTurn>>(*pending_).input.kind,
                    closed_memory ? MemoryStatus::closed : MemoryStatus::unconfirmed, persisted,
                    diagnostic, transfer::move(value));
        if (closed_memory) {
            if (!turn_id.empty()) {
                stagnation_.clear(turn_id);
                if (tool_port_)
                    tool_port_->end_turn(turn_id);
            }
            active_.reset();
        }
        complete<CloseTurn>({transfer::move(memory), persisted, transfer::move(diagnostic)});
    }
    void continue_close() {
        if (!active_)
            return fault_pending({FaultKind::stale, Extent::uncertain, "no matching native turn"});
        if (std::holds_alternative<NoRecord>(active_->boundary)) {
            auto turn_id = active_->lease.turn_id;
            settle_sink(std::get<Request<CloseTurn>>(*pending_).input.kind, MemoryStatus::closed,
                        ClosePoint::not_attempted, {}, {});
            stagnation_.clear(turn_id);
            if (tool_port_)
                tool_port_->end_turn(turn_id);
            active_.reset();
            return complete<CloseTurn>({MemoryClosed{}, ClosePoint::not_attempted, {}});
        }
        auto kind = intent(std::get<Request<CloseTurn>>(*pending_).input.kind);
        if (auto* closing = std::get_if<DialogueCloseReady>(&active_->boundary))
            return consume(owner_->close_turn(closing->ticket, kind));
        if (std::holds_alternative<DialogueTurn>(active_->boundary))
            return closed(std::get<DialogueTurn>(std::exchange(active_->boundary, {})));
        if (auto* batch = std::get_if<DialogueAcceptedBatch>(&active_->boundary))
            return consume(owner_->abort_batch(batch->ticket));
        if (auto* recorded = std::get_if<DialogueToolRecorded>(&active_->boundary))
            return consume(owner_->abort_batch(recorded->ticket));
        if (auto* opened = std::get_if<DialogueOpened>(&active_->boundary)) {
            auto ticket = opened->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(&*error, Extent::uncertain));
            return consume(owner_->preflight(ticket));
        }
        if (auto* needed = std::get_if<DialogueNeedsCompact>(&active_->boundary)) {
            auto ticket = needed->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(&*error, Extent::uncertain));
            return consume(owner_->abandon_active_compact(ticket));
        }
        if (auto* prepared = std::get_if<DialoguePrepared>(&active_->boundary)) {
            auto ticket = prepared->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(&*error, Extent::uncertain));
            return consume(owner_->submit(ticket)); // stopped before any provider submission
        }
        if (auto* draft = std::get_if<DialogueDraft>(&active_->boundary)) {
            auto ticket = draft->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(&*error, Extent::uncertain));
            return consume(owner_->accept(ticket)); // stopped before history publication
        }
        return fault_pending(
            {FaultKind::closure_pending, Extent::uncertain, "missing native record boundary"});
    }
    void deliver_sealed_reply(Ticket ticket) {
        if (!active_ || !pending_)
            return;
        auto* work = std::get_if<Request<Reply>>(&*pending_);
        if (!work || !same(&work->ticket, &ticket))
            return;
        auto* closing = std::get_if<DialogueCloseReady>(&active_->boundary);
        if (!closing || !active_->text)
            return fault_pending(
                {FaultKind::stale, Extent::not_applied, "no exact sealed native answer"});
        auto accepted = std::exchange(active_->text, {}).value();
        std::string body;
        body.reserve(accepted.source.bytes);
        for (auto part = accepted.source.response->message.parts.begin();
             part != accepted.source.response->message.parts.end(); ++part)
            if (auto* text = std::get_if<ir::Text>(&*part))
                body += text->text;
        if (body.size() != accepted.source.bytes)
            fault_pending(
                {FaultKind::schema, Extent::not_applied, "native accepted text extent changed"});
        else if (!closing->prompt_debug)
            complete<Reply>(
                output_.sink->enqueue({active_->binding, active_->message, transfer::move(body)}));
        else {
            auto delivered = output_.sink->enqueue({active_->binding, active_->message, body});
            if (std::holds_alternative<DeliveryRejected>(delivered))
                complete<Reply>(transfer::move(delivered));
            else
                start_reply_debug(closing->ticket, active_->lease.turn_id, transfer::move(body),
                                  transfer::move(delivered));
        }
    }
    void preflight_fence(DialogueTicket ticket, bool finalizing, bool manual) {
        active_->pending_input.reset();
        std::uint64_t reserve = 0;
        if (!manual && active_->round_index && active_->lease.kind == TurnKind::chat &&
            !active_->stop_latched && !finalizing) {
            RoundPreview probe;
            ResidentSlot<HumanInterjection, RoundPreview> receiver(&probe);
            output_.sink->interject(active_->binding, active_->message, receiver.bind_input());
            auto estimate = model::budget::token_count(probe.size, probe.size.chars != 0);
            if (probe.invalid || std::holds_alternative<ir::Error>(estimate))
                return fault_pending(
                    {FaultKind::schema, Extent::not_applied, "invalid pending input budget"});
            reserve = std::get<0>(estimate);
            if (reserve)
                active_->pending_input.emplace(probe.allowance);
        }
        consume(owner_->preflight(ticket, finalizing, manual, reserve));
    }
    std::optional<Fault> admit_fence_input(DialogueTicket ticket, InputAllowance allowance) {
        RoundInput input(lease::access::make_rw(*owner_), ticket,
                         active_->message + "-interject-" + std::to_string(active_->round_index) +
                             "-",
                         allowance);
        ResidentSlot<HumanInterjection, RoundInput> receiver(&input);
        output_.sink->interject(active_->binding, active_->message, receiver.bind_input());
        for (auto id : transfer::Drain{std::exchange(input.admissions, {})})
            input_admitted(transfer::move(id));
        if (input.evidence)
            diagnose(&*input.evidence);
        return transfer::move(input).refusal;
    }
    void complete_active_compact(DialogueActiveCompact value) {
        auto observed = extent(value.report.extent);
        const bool installed = value.report.installed;
        if (!value.report.cancelled || value.report.installed ||
            value.report.extent != model::Extent::not_submitted)
            output_.sink->compact_settled(active_->binding, active_->message,
                                          std::exchange(value.report, {}));
        if (auto* opened = std::get_if<DialogueOpened>(&value.next)) {
            active_->boundary.emplace<DialogueOpened>(*opened);
            if (!installed)
                return complete<Compact>(Compact::Result{CompactionUnchanged{}});
            return complete<Compact>(Compact::Result{CompactionInstalled{}});
        }
        auto terminal = std::visit([](auto item) -> DialogueStep { return transfer::move(item); },
                                   transfer::move(value).next);
        return fail_step<Compact>(transfer::move(terminal), observed);
    }
    void finish_compact_stage(Ticket ticket) {
        if (!pending_ || !compact_stage_receipt_)
            return;
        auto* work = std::get_if<Request<Compact>>(&*pending_);
        if (!work || !same(&work->ticket, &ticket))
            return;
        auto value = std::exchange(compact_stage_receipt_, {});
        complete_active_compact(*transfer::move(value));
    }
    void opening_result(Terminal<Open> result) {
        if (std::holds_alternative<Request<Open>>(*pending_))
            return complete<Open>(transfer::move(result));
        // A proved pre-open failure releases a background reservation without
        // CloseTurn. Discard only this attempt and its admitted tool scope.
        if (auto* error = std::get_if<Fault>(&result);
            error && error->extent == Extent::not_applied && active_) {
            end_event("failed");
            if (active_->tools_admitted)
                tool_port_->end_turn(active_->lease.turn_id);
            active_.reset();
        }
        complete<OpenBackground>(transfer::move(result));
    }
    void consume(DialogueStep step) {
        if (auto* wait = std::get_if<DialogueWait>(&step)) {
            if (wait->delta && active_ && pending_ &&
                std::holds_alternative<Request<Generate>>(*pending_)) {
                output_.sink->preview(
                    {active_->binding, active_->message, std::exchange(wait->delta->text, {})});
                wait->delta.reset();
            }
            return watch(std::get<DialogueWait>(transfer::move(step)));
        }
        if (catalogue_done_)
            return control_result(transfer::move(step));
        if (!pending_)
            return io_fault(UV_EINVAL);
        if (std::holds_alternative<Request<Open>>(*pending_) ||
            std::holds_alternative<Request<OpenBackground>>(*pending_)) {
            if (auto* opened = std::get_if<DialogueOpened>(&step)) {
                if (!opened->point) {
                    auto ticket = opened->ticket;
                    active_->boundary.emplace<DialogueOpened>(*opened);
                    return consume(owner_->checkpoint_opening(ticket));
                }
                auto result = point(std::exchange(opened->point, {}).value());
                active_->boundary.emplace<DialogueOpened>(
                    std::get<DialogueOpened>(transfer::move(step)));
                return opening_result(result);
            }
            if (std::holds_alternative<DialogueFault>(step)) {
                bool published = std::holds_alternative<DialogueOpened>(active_->boundary);
                bool unknown = std::get<DialogueFault>(step).code == DialogueCode::invariant;
                if (!published && !unknown)
                    active_->boundary.emplace<NoRecord>();
                auto error = stopped_or_failed(&step, published ? Extent::applied
                                                      : unknown ? Extent::uncertain
                                                                : Extent::not_applied);
                return opening_result(transfer::move(error));
            }
            auto applied = std::holds_alternative<DialogueCloseReady>(step) ||
                           (std::holds_alternative<DialogueTurn>(step) &&
                            std::get<DialogueTurn>(step).history_opened);
            auto error =
                save_failure(transfer::move(step), applied ? Extent::applied : Extent::not_applied);
            return opening_result(transfer::move(error));
        }
        if (std::holds_alternative<Request<Preflight>>(*pending_)) {
            if (auto* needed = std::get_if<DialogueNeedsCompact>(&step)) {
                auto budget = NeedsCompaction{needed->target, needed->reserved};
                active_->boundary.emplace<DialogueNeedsCompact>(*needed);
                return complete<Preflight>(Preflight::Result{budget});
            }
            if (auto* prepared = std::get_if<DialoguePrepared>(&step)) {
                active_->boundary.emplace<DialoguePrepared>(*prepared);
                if (auto allowance = std::exchange(active_->pending_input, {});
                    allowance && !active_->stop_latched) {
                    if (auto error = admit_fence_input(prepared->ticket, *allowance))
                        return fault_pending(*transfer::move(error));
                    return consume(owner_->preflight(prepared->ticket));
                }
                return complete<Preflight>(Preflight::Result{Prepared{}});
            }
            return fail_step<Preflight>(transfer::move(step), Extent::not_applied);
        }
        if (std::holds_alternative<Request<Compact>>(*pending_)) {
            if (auto* compacted = std::get_if<DialogueActiveCompact>(&step)) {
                if (compacted->report.proposal) {

                    auto ticket = std::get<Request<Compact>>(*pending_).ticket;
                    compact_stage_receipt_.emplace(
                        std::get<DialogueActiveCompact>(transfer::move(step)));
                    auto proposal =
                        std::exchange(compact_stage_receipt_->report.proposal, {}).value();
                    auto admitted = output_.sink->stage_compact_proposal(
                        active_->binding, active_->message, transfer::move(proposal),
                        [this, ticket] { finish_compact_stage(ticket); });
                    if (admitted == Enqueue::queued)
                        return;
                    return finish_compact_stage(ticket);
                }
                return complete_active_compact(
                    std::get<DialogueActiveCompact>(transfer::move(step)));
            }
            // Pre-submission refusal may arrive before a compact run exists.
            // Settle that request now, so idle dispatch cannot resubmit it.
            if (output_.sink->compact_pending(active_->binding, active_->message)) {
                DialogueCompactReport report;
                if (auto* fault = std::get_if<DialogueFault>(&step))
                    report.failure.emplace(*fault);
                if (auto* close = std::get_if<DialogueCloseReady>(&step);
                    close && !close->cancelled)
                    if (close->failure)
                        report.failure.emplace(*close->failure);
                if (auto* turn = std::get_if<DialogueTurn>(&step); turn && !turn->cancelled)
                    if (turn->failure)
                        report.failure.emplace(*turn->failure);
                if (report.failure)
                    output_.sink->compact_settled(active_->binding, active_->message,
                                                  transfer::move(report));
            }
            return fail_step<Compact>(transfer::move(step), Extent::not_applied);
        }
        if (std::holds_alternative<Request<Generate>>(*pending_)) {
            if (auto* draft = std::get_if<DialogueDraft>(&step)) {
                active_->boundary.emplace<DialogueDraft>(*draft);
                return complete<Generate>(Generate::Result{DraftRef{draft->ticket.sequence}});
            }
            auto observed = std::holds_alternative<DialogueCloseReady>(step)
                                ? extent(std::get<DialogueCloseReady>(step).extent)
                            : std::holds_alternative<DialogueTurn>(step)
                                ? extent(std::get<DialogueTurn>(step).extent)
                                : Extent::uncertain;
            return fail_step<Generate>(transfer::move(step), observed);
        }
        if (std::holds_alternative<Request<Accept>>(*pending_)) {
            if (auto* batch = std::get_if<DialogueAcceptedBatch>(&step);
                batch && batch->accepted && !batch->calls.empty()) {
                std::vector<CallId> ordered;
                ordered.reserve(batch->calls.size());
                for (auto item = batch->calls.cbegin(); item != batch->calls.cend(); ++item)
                    ordered.push_back({item->call_id});
                std::optional<MidTextRef> mid;
                std::variant<std::monostate, MidTextRef> mid_variant{std::monostate{}};
                // Background observations deliver a final task notice without a human preview route.
                if (auto text = answer(batch->accepted);
                    active_->lease.kind == TurnKind::chat && text && text->bytes > 0) {
                    mid.emplace(MidTextRef{batch->batch, *transfer::move(text)});
                    mid_variant.emplace<MidTextRef>(*mid);
                }
                auto batch_id = batch->batch;
                active_->batch.emplace(
                    ActiveBatch{batch_id, batch->accepted, batch->calls, transfer::move(mid), 0});
                active_->boundary.emplace<DialogueAcceptedBatch>(
                    std::get<DialogueAcceptedBatch>(transfer::move(step)));
                return complete<Accept>(Accept::Result{Batch{
                    BatchRef{batch_id}, transfer::move(ordered), transfer::move(mid_variant)}});
            }
            if (auto* accepted = std::get_if<DialogueCloseReady>(&step);
                accepted && accepted->accepted) {
                auto text = answer(accepted->accepted);
                if (!text)
                    return fail_step<Accept>(transfer::move(step), Extent::applied);
                active_->text.emplace(TextRef{accepted->ticket.sequence, *transfer::move(text)});
                active_->boundary.emplace<DialogueCloseReady>(
                    std::get<DialogueCloseReady>(transfer::move(step)));
                return complete<Accept>(Accept::Result{Answer{*active_->text}});
            }
            return fail_step<Accept>(transfer::move(step), Extent::not_applied);
        }
        if (std::holds_alternative<Request<SealRound>>(*pending_)) {
            if (auto* sealed = std::get_if<DialogueCloseReady>(&step);
                sealed && sealed->round_point) {
                auto result = point(*sealed->round_point);
                if (sealed->batch_round) {
                    active_->batch.reset();
                    if (tool_port_)
                        tool_port_->seal_batch(active_->lease.turn_id);
                }
                active_->boundary.emplace<DialogueCloseReady>(
                    std::get<DialogueCloseReady>(transfer::move(step)));
                return complete<SealRound>(result);
            }
            return fail_step<SealRound>(transfer::move(step), Extent::uncertain);
        }
        if (std::holds_alternative<Request<CloseTurn>>(*pending_)) {
            if (std::holds_alternative<DialogueTurn>(step))
                return closed(std::get<DialogueTurn>(transfer::move(step)));
            if (std::holds_alternative<DialogueCloseReady>(step)) {
                active_->boundary.emplace<DialogueCloseReady>(
                    std::get<DialogueCloseReady>(transfer::move(step)));
                return continue_close();
            }
            return fault_pending(stopped_or_failed(&step, Extent::uncertain));
        }
        fault_pending(
            {FaultKind::unsupported, Extent::not_applied, "not a native human text effect"});
    }
    void profile_wake(IdentityPromptWake wake) {
        if (pending_ && std::holds_alternative<Request<Compact>>(*pending_))
            return auto_profile_step(auto_profile_(wake));
        control_result(wake);
    }
    void auto_profile_step(AutoProfileResult value) {
        auto* needed = active_ ? std::get_if<DialogueNeedsCompact>(&active_->boundary) : nullptr;
        if (!needed || !pending_ || !std::holds_alternative<Request<Compact>>(*pending_))
            return io_fault(UV_EINVAL);
        if (auto* wait = std::get_if<IdentityPromptWait>(&value)) {
            identity_wait_.emplace(*wait);
            return watch_fd(wait->fd);
        }
        auto ticket = needed->ticket;
        if (auto_cancelled_) {
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(&*error, Extent::not_applied));
            return consume(owner_->abandon_active_compact(ticket));
        }
        if (std::holds_alternative<DialogueFault>(value))
            return consume(owner_->refuse_active_compact(
                ticket, std::get<DialogueFault>(transfer::move(value))));
        auto now = dialogue_timestamp();
        persistence::Hash random{};
        if (!now || RAND_bytes(random.data(), static_cast<int>(random.size())) != 1)
            return consume(
                owner_->refuse_active_compact(ticket, DialogueFault{DialogueCode::invalid}));
        auto surface = compact_tools();
        consume(owner_->compact_active(
            ticket, {"auto-compact:" + persistence::hex(random),
                     *transfer::move(now),
                     recipe_->archive_timezone,
                     recipe_->policy.generation,
                     recipe_->policy.request,
                     recipe_->limits,
                     recipe_->compact_timeout_ms,
                     std::get<std::vector<prompt::EpochContribution>>(transfer::move(value)),
                     recipe_->memory_proposals,
                     {},
                     std::exchange(surface.first, {}),
                     transfer::move(surface).second}));
    }
    void begin(Request<Open>* request) {
        auto user = std::exchange(request->input.opening, {});
        auto lease = request->ticket.owner;
        active_.emplace(Active{lease, user.binding, user.message_id, NoRecord{}});
        if (bool(user.text) == bool(user.human_body) || user.body || user.binding.empty() ||
            request->ticket.owner.kind != TurnKind::chat || lease.turn_id != user.message_id) {
            return complete<Open>(
                Fault{FaultKind::schema, Extent::not_applied, "invalid native human opening"});
        }
        if (user.human_body) {
            auto body = user.human_body->code();
            if (body != history::HumanBodyCode::ok) {
                const bool unsupported = body == history::HumanBodyCode::requires_artifact_exposure;
                auto diagnostic = unsupported ? "Native human body requires artifact exposure."
                                              : "Invalid native human semantic body.";
                output_.sink->diagnose({DialogueCode::invalid,
                                        unsupported ? FaultKind::unsupported : FaultKind::schema,
                                        diagnostic});
                return complete<Open>(
                    Fault{unsupported ? FaultKind::unsupported : FaultKind::schema,
                          Extent::not_applied, diagnostic});
            }
        }
        auto text = std::exchange(user.text, {}).value_or(std::string{});
        begin_text(transfer::move(text), transfer::move(user).human_body, {});
    }
    void begin_observation(BackgroundInput input, Lease lease) {
        if (!input.reference || input.turn_id != lease.turn_id ||
            lease.kind != TurnKind::background)
            return opening_result(Fault{FaultKind::schema, Extent::not_applied,
                                        "invalid native observation identity"});
        auto opening = output_.sink->take_observation(transfer::move(input));
        if (!opening)
            return opening_result(
                Fault{FaultKind::stale, Extent::not_applied, "unavailable native observation"});
        if (opening->binding.empty() || (opening->route && opening->route->scope.empty()) ||
            opening->text.empty() || !ir::valid_utf8(opening->text))
            return opening_result(
                Fault{FaultKind::schema, Extent::not_applied, "invalid native observation"});
        active_.emplace(
            Active{lease, std::exchange(opening->binding, {}), lease.turn_id, NoRecord{}});
        auto text = std::exchange(opening->text, {});
        begin_text(transfer::move(text), {}, transfer::move(opening));
    }
    void begin_text(std::string text, std::optional<history::HumanBody> human_body,
                    std::optional<ObservationOpening> observation) {
        auto lease = active_->lease;
        if (!recipe_) {
            auto diagnostic = selection_absent_ ? "No active model. Select one with /model."
                                                : "Native selected model recipe unavailable.";
            output_.sink->diagnose(
                {DialogueCode::settings_unobserved, FaultKind::unavailable, diagnostic});
            return opening_result(Fault{FaultKind::unavailable, Extent::not_applied, diagnostic});
        }
        auto now = dialogue_timestamp();
        if (!now)
            return opening_result(Fault{FaultKind::unavailable, Extent::not_applied,
                                        "opening timestamp unavailable"});
        auto epoch = owner_->epoch();
        if (auto* error = std::get_if<DialogueFault>(&epoch)) {
            diagnose(&*error);
            return opening_result(failure(&*error, Extent::not_applied));
        }
        auto observed = std::get<prompt::EpochObservation>(transfer::move(epoch));
        auto policy = recipe_->policy;
        policy.timestamp.assign(*now);
        auto surface = recipe_->surface;
        const auto mounted = tool_port_ && tool_port_->tools_enabled();
        auto frozen_tools = mounted ? tool_port_->frozen_tools() : recipe_->frozen_tools;
        bool tools_enabled = mounted || recipe_->tools_enabled;
        if (mounted)
            surface.policy.tool_choice.assign(tool_port_->tool_choice());
        auto opening = observation
                           ? OpeningContext{std::exchange(observation->route, {}),
                                            {},
                                            std::exchange(observation->destinations, {})}
                           : output_.sink->take_opening_context(active_->binding, active_->message);
        if (opening.route)
            active_->opening_route.emplace(*opening.route);
        wire_json::replace(
            &turn_event_, route_event(lease.turn_id, opening.route.value_or(channel::UserRoute{})));
        wire_json::put(&turn_event_, "round", 0);
        wire_json::put(&turn_event_, "tool_count", 0);
        events_.fire("turn.start", turn_event_, events_.observed() ? observed_model() : nullptr);
        if (tool_port_ && !tool_port_->begin_turn(lease.turn_id, std::exchange(opening.route, {}),
                                                  std::exchange(opening.destinations, {})))
            return opening_result(Fault{FaultKind::unavailable, Extent::not_applied,
                                        "native tool turn admission failed"});
        active_->tools_admitted = bool(tool_port_);

        auto contributions = observed.cold()
                                 ? (recipe_->persisted_identity && tools_enabled
                                        ? prompt::with_tool_authors(recipe_->cold, tool_guidance())
                                        : recipe_->cold)
                                 : recipe_->warm;
        active_->boundary.emplace<std::monostate>();
        auto turn = lease.turn_id;
        auto response = turn + "-assistant";
        consume(
            owner_->begin({transfer::move(turn),
                           active_->message,
                           transfer::move(text),
                           *transfer::move(now),
                           transfer::move(response),
                           observation ? "resident-observation" : "resident-human-text",
                           transfer::move(observed),
                           transfer::move(contributions),
                           prompt::RuntimePlacement::history,
                           transfer::move(policy),
                           transfer::move(surface),
                           recipe_->limits,
                           recipe_->timeout_ms,
                           recipe_->stream,
                           false,
                           bool(auto_profile_),
                           transfer::move(human_body),
                           transfer::move(frozen_tools),
                           tools_enabled,
                           transfer::move(opening).handoffs,
                           observation ? DialogueSource::observation : DialogueSource::human,
                           observation ? std::exchange(observation->capture, {}) : std::nullopt}));
    }
    struct Member {
        ir::Json event;
        uint64_t started = 0, elapsed = 0;
        bool show = false;
        std::optional<ToolCallOutcome> result;
    };
    struct Group {
        size_t first;
        uint64_t generation;
        execution::read_window::Window order;
        std::vector<Member> slots;
        Group(size_t i, uint64_t g, execution::read_window::Window::Plan plan)
            : first(i), generation(g), order(plan), slots(plan.size()) {}
    };
    std::optional<Group> group_;
    void start_event(Member* slot, ir::ToolCall const* call, CallPosition position) {
        slot->started = uv_hrtime();
        auto component = call->name;
        if (component == "call_tool") {
            for (auto key : {"alias", "name"}) {
                if (!call->arguments.contains(key) || !call->arguments[key].is_string() ||
                    call->arguments[key] == "")
                    continue;
                component.assign(call->arguments[key].get<std::string>());
                break;
            }
        }
        wire_json::replace(&slot->event, {{"turn_id", active_->lease.turn_id},
                                          {"call_id", call->call_id},
                                          {"tool_name", call->name},
                                          {"subsystem", "execution"},
                                          {"component", transfer::move(component)}});
        wire_json::put(&turn_event_, "tool_count", ++active_->observed_calls);
        wire_json::put(&slot->event, "tool_count", active_->observed_calls);
        wire_json::put(&slot->event, "round", active_->round_index + 1);
        slot->show = active_->lease.kind == TurnKind::chat &&
                     output_.sink->tool_activity(active_->binding, active_->message);
        if (slot->show) {
            channel::ToolEcho started{channel::EchoCode::ready};
            started.round = active_->round_index + 1;
            started.tool_name.assign(slot->event["component"].get<std::string>());
            wire_json::replace(&started.activity,
                               execution::activity_start(call->name,
                                                         lease::access::make_ro(call->arguments),
                                                         active_->observed_calls));
            output_.sink->tool_echo(active_->binding, active_->message, transfer::move(started));
        }
        events_.fire("turn.tool_call_before", slot->event,
                     events_.observed() && position.index == 0 ? observed_model() : nullptr);
    }
    void unpublished_failure(Fault failure) {
        active_->invoking_tool = false;
        fault_pending(transfer::move(failure));
    }
    void abort_group(Fault fault) {
        if (group_) {
            for (auto slot = group_->slots.begin(); slot != group_->slots.end(); ++slot) {
                if (!slot->result)
                    continue;
                auto out = std::exchange(slot->result, {}).value();
                merge_group_abort(&fault, &out);
                if (auto* result = std::get_if<ToolCallResult>(&out)) {
                    return result->settle(
                        ToolFacetDeliveryAction::abort,
                        ff_static::bind_once(
                            [port = deliveries_.port()](auto fault, bool ok) {
                                if (!ok) {
                                    fault.extent = Extent::uncertain;
                                    fault.diagnostic += "; pending delivery abort failed";
                                }
                                port->call<&Impl::abort_group>(transfer::move(fault));
                            },
                            transfer::move(fault)));
                }
            }
            group_.reset();
            if (active_)
                active_->invoking_tool = false;
        }
        fault_pending(transfer::move(fault));
    }
    void consume_slot(Ticket ticket, size_t part, CallPosition pos) {
        auto claim = group_->order.claim();
        if (!claim || group_->first + claim->index != pos.index)
            return abort_group({FaultKind::stale, Extent::uncertain, "invalid tool group claim"});
        auto* slot = &group_->slots[claim->index];
        auto const* call = &std::get<ir::ToolCall>(active_->batch->response->message.parts[part]);
        active_->show_activity = slot->show;
        active_->tool_started_ns = slot->started;
        auto result = std::exchange(slot->result, {}).value();
        if (std::holds_alternative<ToolTransform>(result))
            return abort_group(
                {FaultKind::schema, Extent::uncertain, "unexpected parallel transform"});
        finish_invoke(ticket, call->call_id, call->name, part, transfer::move(result));
    }
    void receive_member(size_t i, ToolCallOutcome out) {
        auto* item = &group_->slots[i];
        item->elapsed = uv_hrtime() - item->started;
        auto* result = std::get_if<ToolCallResult>(&out);
        wire_json::put(&item->event, "ok", result && result->result.value.ok);
        if (!result || !result->result.value.ok)
            events_.fire("turn.tool_call_failed", item->event);
        events_.fire("turn.tool_call_after", std::exchange(item->event, {}));
        item->result.emplace(transfer::move(out));
    }
    void launch_member(size_t i, CallPosition pos, std::function<void()> resume) {
        auto const* loc = &active_->batch->calls[pos.index];
        auto const* call =
            &std::get<ir::ToolCall>(active_->batch->response->message.parts[loc->part_index]);
        auto* slot = &group_->slots[i];
        start_event(slot, call, pos);
        auto done = [port = deliveries_.port(), i,
                     resume = transfer::move(resume)](ToolCallOutcome out) {
            port->call<&Impl::receive_member>(i, transfer::move(out));
            resume();
        };
        if (tool_port_->parallel_generation(lease::access::make_ro(*call)) != group_->generation)
            return done(Fault{FaultKind::stale, Extent::not_applied,
                              "tool generation changed before admission"});
        ToolCallRequest req{active_->lease.turn_id, call->call_id,        call->name,
                            call->arguments,        active_->round_index, pos};
        if (tool_port_->submit_call(transfer::move(req), done) != Enqueue::queued)
            done(Fault{FaultKind::unavailable, Extent::not_applied,
                       "parallel tool admission failed"});
    }
    void join_group(bool ok, Ticket ticket, size_t part, CallPosition pos) {
        namespace rw = execution::read_window;
        for (size_t i = 0; i < group_->slots.size(); ++i) {
            auto* slot = &group_->slots[i];
            if (!slot->result) {
                ok = false;
                continue;
            }
            auto* result = std::get_if<ToolCallResult>(&*slot->result);
            if (group_->order.receive(i, result && result->result.value.ok
                                             ? rw::Outcome::success
                                             : rw::Outcome::failed) == rw::Receipt::invalid)
                ok = false;
        }
        if (!ok)
            return abort_group(
                {FaultKind::unavailable, Extent::uncertain, "tool group join failed"});
        consume_slot(ticket, part, pos);
    }
    void submit_tool(Ticket ticket, std::size_t part_index, CallPosition position,
                     std::optional<ToolTransformResult> resumed) {
        auto const* call =
            &std::get<ir::ToolCall>(active_->batch->response->message.parts[part_index]);
        active_->invoking_tool = true;
        const bool resumed_once = resumed.has_value();
        if (!resumed_once) {
            if (group_)
                return consume_slot(ticket, part_index, position);
            auto gen = tool_port_->parallel_generation(lease::access::make_ro(*call));
            if (gen) {
                auto const* batch = &*active_->batch;
                std::vector<GroupJob> jobs;
                for (size_t n = 0; n < 8 && position.index + n < position.count &&
                                   n < UINT64_MAX - position.sequence;
                     ++n) {
                    auto const* loc = &(batch->calls[position.index + n]);
                    auto const* parts = &batch->response->message.parts;
                    if (loc->part_index >= parts->size())
                        break;
                    auto* item = std::get_if<ir::ToolCall>(&(*parts)[loc->part_index]);
                    if (!item || item->call_id != loc->call_id ||
                        tool_port_->parallel_generation(
                            lease::access::make_ro(std::as_const(*item))) != gen)
                        break;
                    jobs.emplace_back([port = deliveries_.port(), n,
                                       position](std::function<void()> resume) {
                        port->call<&Impl::launch_member>(
                            n,
                            CallPosition{position.index + n, position.count, position.sequence + n},
                            transfer::move(resume));
                    });
                }
                if (jobs.size() > 1) {
                    auto plan = execution::read_window::Window::admitted_group(jobs.size());
                    if (!plan)
                        return fault_pending(
                            {FaultKind::schema, Extent::not_applied, "invalid tool group size"});
                    group_.emplace(position.index, gen, *plan);
                    if (!run_tool_group(transfer::move(jobs), [port = deliveries_.port(), ticket,
                                                               part_index, position](bool ok) {
                            port->call<&Impl::join_group>(ok, ticket, part_index, position);
                        }))
                        abort_group({FaultKind::unavailable, Extent::not_applied,
                                     "tool group admission failed"});
                    return;
                }
            }
            Member slot;
            start_event(&slot, call, position);
            active_->show_activity = slot.show;
            active_->tool_started_ns = slot.started;
            wire_json::replace(&tool_event_, transfer::move(slot).event);
        }
        ToolCallRequest request{
            active_->lease.turn_id, call->call_id, call->name, call->arguments,
            active_->round_index,   position,      true,       transfer::move(resumed)};
        // A hint from the accepted batch only. Invoke and delivery remain scalar.
        auto width = resumed_once ? 1 : tool_port_->source_width(call->name);
        for (auto i = position.index + 1; i < position.count && i - position.index < width; ++i) {
            auto const* next = &active_->batch->calls[i];
            auto const* parts = &active_->batch->response->message.parts;
            if (next->part_index >= parts->size())
                break;
            auto candidate = std::get_if<ir::ToolCall>(&(*parts)[next->part_index]);
            if (!candidate || candidate->name != call->name ||
                candidate->call_id != next->call_id || !candidate->arguments.is_object() ||
                ir::validate_wire_json(&candidate->arguments) ||
                !ir::valid_utf8(candidate->call_id))
                break;
            request.following.push_back(candidate->arguments);
        }
        auto admitted = tool_port_->submit_call(
            transfer::move(request),
            ff_static::bind_once(
                [this, ticket, part_index, resumed_once](auto call_id, auto tool_name,
                                                         ToolCallOutcome outcome) {
                    if (resumed_once && std::holds_alternative<ToolTransform>(outcome))
                        outcome.emplace<Fault>(FaultKind::schema, Extent::uncertain,
                                               "repeated tool transformation");
                    finish_invoke(ticket, transfer::move(call_id), transfer::move(tool_name),
                                  part_index, transfer::move(outcome));
                },
                call->call_id, call->name));
        if (admitted != Enqueue::queued) {
            active_->invoking_tool = false;
            fault_pending({FaultKind::unavailable, Extent::not_applied,
                           "native tool execution port rejected call"});
        }
    }
    void resume_transform(Ticket ticket, std::size_t index, DialogueSideReceipt receipt) {
        auto* work = active_ && pending_ ? std::get_if<Request<Invoke>>(&*pending_) : nullptr;
        if (!work || !same(&work->ticket, &ticket))
            return;
        active_->invoking_tool = false;
        if (std::holds_alternative<Fault>(receipt))
            return fault_pending(std::get<Fault>(transfer::move(receipt)));
        ToolTransformResult answer{false, "isolated generation unavailable, not submitted"};
        if (auto* step = std::get_if<DialogueStep>(&receipt)) {
            if (auto* error = std::get_if<DialogueFault>(step))
                diagnose(&*error);
            if (auto* done = std::get_if<DialogueTurn>(step)) {
                if (done->cleanup) {
                    diagnose(&*done->cleanup);
                    return fault_pending(failure(&*done->cleanup, Extent::uncertain));
                }
                if (done->failure)
                    diagnose(&*done->failure);
                if (done->cancelled)
                    return fault_pending(
                        {FaultKind::unavailable, Extent::uncertain, "tool transform cancelled"});
                if (done->response && done->joined && !done->failure) {
                    answer.completed = true;
                    answer.text.clear();
                    for (auto part = done->response->message.parts.begin();
                         part != done->response->message.parts.end(); ++part)
                        if (auto* segment = std::get_if<ir::Text>(&*part))
                            answer.text += segment->text;
                } else if (done->extent == model::Extent::submitted)
                    answer.text.assign(
                        "isolated generation failed after submission, do not automatically retry");
                else if (done->extent != model::Extent::not_submitted)
                    answer.text.assign(
                        "isolated generation failed with unknown submission, do not automatically retry");
            }
        }
        submit_tool(ticket, index, work->input.position, transfer::move(answer));
    }
    void finish_invoke(Ticket ticket, std::string call_id, std::string tool_name,
                       std::size_t part_index, ToolCallOutcome outcome) {
        if (!on_owner())
            return;
        auto* work = active_ && pending_ ? std::get_if<Request<Invoke>>(&*pending_) : nullptr;
        if (!work || !same(&work->ticket, &ticket)) {
            auto* late = std::get_if<ToolCallResult>(&outcome);
            if (late)
                late->settle(ToolFacetDeliveryAction::abort, [](bool ok) {
                    if (!ok)
                        std::fputs("retired tool delivery abort failed\n", stderr);
                });
            return;
        }
        active_->invoking_tool = false;
        if (std::holds_alternative<Fault>(outcome))
            return fault_pending(std::get<Fault>(transfer::move(outcome)));
        auto batch_ticket = [this]() -> std::optional<DialogueTicket> {
            if (auto* batch = std::get_if<DialogueAcceptedBatch>(&active_->boundary))
                return batch->ticket;
            if (auto* recorded = std::get_if<DialogueToolRecorded>(&active_->boundary))
                return recorded->ticket;
            return {};
        }();
        if (std::holds_alternative<ToolTransform>(outcome)) {
            if (!batch_ticket || !active_->batch)
                return fault_pending(
                    {FaultKind::stale, Extent::not_applied, "transform outside native tool batch"});
            if (side_)
                return resume_transform(ticket, part_index,
                                        DialogueStep{DialogueFault{DialogueCode::busy}});
            active_->invoking_tool = true;
            side_.emplace(Side{{},
                               {},
                               [this, ticket, part_index](DialogueSideReceipt receipt) {
                                   resume_transform(ticket, part_index, transfer::move(receipt));
                               },
                               {},
                               true});
            return consume_side(
                owner_->transform(*batch_ticket, transfer::move(call_id),
                                  std::get<ToolTransform>(transfer::move(outcome))));
        }
        auto result = std::get<ToolCallResult>(transfer::move(outcome));
        auto abort_unpublished = [this, target = &result](Fault failure) {
            active_->invoking_tool = true;
            target->settle(ToolFacetDeliveryAction::abort,
                           ff_static::bind_once(
                               [port = deliveries_.port()](auto failure, bool aborted) {
                                   if (!aborted)
                                       failure.diagnostic += "; tool delivery abort failed";
                                   port->call<&Impl::unpublished_failure>(transfer::move(failure));
                               },
                               transfer::move(failure)));
        };
        if (!batch_ticket || !active_->batch)
            return abort_unpublished(
                {FaultKind::stale, Extent::applied, "missing active native tool batch"});
        auto now = dialogue_timestamp();
        if (!now)
            return abort_unpublished({FaultKind::unavailable, Extent::applied,
                                      "native timestamp unavailable for tool result"});
        auto const* value = &result.result.value;
        if (!ir::valid_utf8(value->content) ||
            (value->structured && ir::validate_wire_json(&*value->structured)))
            return abort_unpublished(
                {FaultKind::schema, Extent::applied, "invalid native tool result encoding"});
        const bool tool_ok = result.result.value.ok;
        tool_done(tool_ok);
        const bool complete_result = tool_ok && value->snapshot_refs.empty();
        const bool stop_after_batch = result.stop_after_batch;
        active_->last_tool_name.assign(tool_name);
        active_->last_tool_summary.assign(
            result.result.value.content.size() > 200
                ? result.result.value.content.substr(
                      0, utf8::prefix_end(result.result.value.content, 200))
                : result.result.value.content);
        std::string structured = result.stagnation_structured_json
                                     ? std::exchange(*result.stagnation_structured_json, {})
                                 : result.result.structured_json ? *result.result.structured_json
                                 : result.result.value.structured
                                     ? result.result.value.structured->dump()
                                     : std::string("{}");
        std::string text = result.stagnation_text ? std::exchange(*result.stagnation_text, {})
                                                  : result.result.value.content;
        auto verdict = stagnation_.observe_accepted(
            {active_->lease.turn_id, active_->batch->response, part_index, call_id,
             result.provider_id,
             turn_guard::ResultFields{
                 tool_ok, {transfer::move(structured)}, transfer::move(text)}});
        const bool stagnated = verdict.code == turn_guard::DigestCode::ok &&
                               verdict.verdict.kind != turn_guard::Kind::ok;
        auto advice = (result.finalization_required || stagnated) ? ToolLoopAdvice::finalize
                                                                  : ToolLoopAdvice::continue_loop;
        if (tool_ok && tool_name == "search_tools" && verdict.code == turn_guard::DigestCode::ok &&
            verdict.verdict.last_repeated && advice == ToolLoopAdvice::continue_loop)
            result.result.value.content.append(
                "\nNo new information from this identical search. Reuse the previous result or change the query or filters.");
        // The admitted Invoke owns the completion through commit and final ACK.
        // Publishing the context can fail independently after a successful commit.
        bool whole = result.publishes_full_result() && active_->opening_route &&
                     !active_->opening_route->scope.empty();
        bool delivery = whole || result.commit_delivery || result.abort_delivery ||
                        result.acknowledge || result.physical_delivery;
        auto error = owner_->publish_tool_result(
            *batch_ticket, call_id, std::exchange(result.result, {}), *transfer::move(now),
            delivery, std::exchange(result.success_hint, {}), std::exchange(result.contexts, {}));
        active_->invoking_tool = true;
        delivering_.emplace(transfer::move(result));
        bool refused = bool(error);
        auto accepted = ff_static::bind_once(
            [port = deliveries_.port(), point = *batch_ticket, whole,
             complete_result](auto fault, auto notice, bool committed) {
                port->call<&Impl::finish_tool_commit>(point, committed, whole, complete_result,
                                                      transfer::move(fault),
                                                      transfer::move(notice));
            },
            transfer::move(error),
            InvokeNotice{transfer::move(call_id), tool_ok, stop_after_batch, advice});
        if (refused)
            return accepted(false);
        delivering_->settle(ToolFacetDeliveryAction::commit, transfer::move(accepted));
    }
    struct InvokeNotice {
        std::string call_id;
        bool tool_ok, stop_after_batch;
        ToolLoopAdvice advice;
        std::string echo_tag{}, echo_alias{};
    };
    void finish_tool_commit(DialogueTicket point, bool committed, bool whole, bool complete_result,
                            std::optional<DialogueFault> error, InvokeNotice notice) {
        auto step = error ? DialogueStep{transfer::move(error).value()}
                          : owner_->finish_tool_result(point, committed);
        if (committed)
            events_.fire("turn.tool_result_committed", {{"turn_id", active_->lease.turn_id},
                                                        {"call_id", notice.call_id},
                                                        {"complete", complete_result}});
        if (committed && whole)
            delivering_->full_publication(active_->opening_route->scope);
        auto result = std::exchange(delivering_, {}).value();
        notice.echo_tag.assign(std::exchange(result.echo_tag, {}));
        notice.echo_alias.assign(std::exchange(result.echo_alias, {}));
        result.settle(
            committed ? ToolFacetDeliveryAction::acknowledge : ToolFacetDeliveryAction::abort,
            ff_static::bind_once(
                [port = deliveries_.port(), published = committed](auto held, auto notice,
                                                                   bool settled) {
                    port->call<&Impl::finish_tool_settlement>(transfer::move(held), published,
                                                              transfer::move(notice), settled);
                },
                transfer::move(step), transfer::move(notice)));
    }
    void finish_tool_settlement(DialogueStep step, bool published, InvokeNotice notice,
                                bool settled) {
        active_->invoking_tool = false;
        const char* detail = published ? "tool delivery acknowledgement failed after publication"
                                       : "tool delivery abort failed";
        if (auto* recorded = std::get_if<DialogueToolRecorded>(&step)) {
            // This exact receipt has survived L1 commit, context publication and
            // delivery acknowledgement. Neither retries nor replay invoke this edge.
            if (settled && active_->lease.kind == TurnKind::chat) {
                auto* active = &*active_;
                auto echo = owner_->tool_echo(
                    *recorded, notice.call_id, notice.echo_tag, active->round_index + 1,
                    active->show_activity
                        ? active->observed_calls - (group_ ? group_->first + group_->slots.size() -
                                                                 1 - active->batch->recorded
                                                           : 0)
                        : 0,
                    notice.echo_alias);
                if (!notice.echo_alias.empty())
                    echo.tool_name.assign(std::exchange(notice.echo_alias, {}));
                if (group_) {
                    echo.elapsed_ms =
                        group_->slots[active->batch->recorded - group_->first].elapsed / 1000000;
                } else
                    echo.elapsed_ms = (uv_hrtime() - active->tool_started_ns) / 1000000;
                output_.sink->tool_echo(active->binding, active->message, transfer::move(echo));
            }
            active_->boundary.emplace<DialogueToolRecorded>(
                std::get<DialogueToolRecorded>(transfer::move(step)));
            ++active_->batch->recorded;
            if (!settled)
                return fault_pending({FaultKind::transport, Extent::applied, detail});
            if (group_) {
                namespace rw = execution::read_window;
                if (group_->order.settle(active_->batch->recorded - 1 - group_->first,
                                         rw::Delivery::committed) == rw::Settlement::invalid)
                    return abort_group(
                        {FaultKind::stale, Extent::applied, "invalid tool group settlement"});
                if (group_->order.settled())
                    group_.reset();
            }
            return complete<Invoke>(RecordedResult{CallId{std::exchange(notice.call_id, {})},
                                                   notice.tool_ok, notice.stop_after_batch,
                                                   notice.advice});
        }

        auto error = save_failure(transfer::move(step), Extent::applied);
        if (!settled) {
            error.diagnostic += "; ";
            error.diagnostic += detail;
        }
        fault_pending(transfer::move(error));
    }
    std::string fallback_reply() const {
        if (!active_ || active_->last_tool_name.empty())
            return {};
        return "I stopped the tool loop to avoid getting stuck. Latest observation from " +
               active_->last_tool_name + ": " + active_->last_tool_summary;
    }

  public:
    bool bind_auto_profile(AutoProfilePort port) {
        if (!on_owner() || auto_profile_ || !port || active_ || pending_)
            return false;
        lease::access::make_rw(auto_profile_).assign(transfer::move(port));
        return true;
    }
    prompt::ToolGuidance tool_guidance() const {
        return tool_port_ ? tool_port_->guidance() : prompt::ToolGuidance{};
    }
    void fire_core_event(std::string topic, ir::Json event) {
        events_.fire(transfer::move(topic), transfer::move(event));
    }
    std::uint64_t subscribe_core_events(ObservationPort sink) {
        events_.seed_model(observed_model());
        return events_.subscribe(transfer::move(sink));
    }
    void unsubscribe_core_events(std::uint64_t id) {
        events_.unsubscribe(id);
    }
    bool bind_failure_observer(TurnFailureObserver observer) {
        if (!on_owner() || failure_observer_ || !observer || active_ || pending_)
            return false;
        lease::access::make_rw(failure_observer_).assign(transfer::move(observer));
        return true;
    }
    bool bind_tool_port(port::Owner<ToolExecutionPort> port) {
        if (!on_owner() || tool_port_ || !port || active_ || pending_)
            return false;
        lease::access::make_rw(tool_port_).assign(transfer::move(port));
        if (recipe_) {
            if (auto tools = tool_port_->frozen_tools()) {
                lease::access::make_rw(recipe_->frozen_tools).assign(transfer::move(tools));
                recipe_->tools_enabled = true;
                recipe_->surface.policy.tool_choice.assign("auto");
            }
        }
        return true;
    }
    bool supports_compaction() const noexcept {
        return bool(auto_profile_);
    }
    bool attach(uv_loop_t* loop, std::unique_ptr<DialogueOwner> owner, std::uint64_t generation,
                std::optional<DialogueTextRecipe> recipe,
                port::Owner<DialogueTextSink> sink) noexcept {
        auto valid_recipe = [recipe = recipe ? &*recipe : nullptr, generation]() {
            if (!recipe)
                return true;
            if (recipe->policy.generation != generation || !recipe->surface.suffix.empty())
                return false;
            if (recipe->tools_enabled)
                return (recipe->surface.policy.tool_choice == "auto" ||
                        recipe->surface.policy.tool_choice == "none") &&
                       (!recipe->frozen_tools || recipe->frozen_tools->unique_names);
            return recipe->surface.policy.tool_choice == "none" && !recipe->frozen_tools;
        };
        if (owner_ || !owner || !sink || !generation || !valid_recipe() ||
            !std::holds_alternative<prompt::EpochObservation>(owner->epoch()))
            return false;
        owner_thread_.emplace();
        poisoned_ = false;
        last_sequence_ = 0;
        loop_ = loop;
        lease::access::make_rw(owner_).assign(transfer::move(owner));
        lease::access::make_rw(output_.sink).assign(transfer::move(sink));
        catalogue_generation_ = generation;
        selection_absent_ = !recipe;
        if (recipe)
            recipe_.emplace(transfer::move(recipe).value());
        else
            recipe_.reset();
        return true;
    }
    auto output() const {
        return lease::access::make_ro(output_);
    }
    struct RefreshReceiver {
        using value_type = RefreshSourceAwaitable::async_result_type;
        Impl* owner;
        void emplace(value_type result) noexcept {
            if (result.has_value())
                owner->control_result(RefreshSourceObserved{transfer::move(result).value()});
            else
                owner->control_result(Fault{FaultKind::transport, Extent::not_applied,
                                            "native catalogue source read: " +
                                                std::to_string(result.error().system)});
        }
    };
    void start_refresh(RefreshSourceReadRequest value) {
        static const auto blueprint =
            flux_foundry::make_blueprint<RefreshReadJob, RefreshFlowError>() |
            ff_static::await_inline<RefreshSourceAwaitable>() | flux_foundry::end();
        RefreshReceiver receiver{this};
        auto runner = flux_foundry::make_runner_view(blueprint, receiver);
        if (!runner(RefreshReadJob{loop_, transfer::move(value).source}))
            receiver.emplace(flux_foundry::error_t<RefreshFlowError>{RefreshFlowError{UV_ENOMEM}});
    }
    struct ReplyDebugReceiver {
        using value_type = ReplyDebugAwaitable::async_result_type;
        Impl* owner;
        DialogueTicket ticket;
        void emplace(value_type result) noexcept {
            if (!result.has_value())
                std::fputs("native private reply diagnostic worker refused\n", stderr);
            auto code = result.has_value() ? result.value() : model::PromptDebugCode::write_failed;
            if (!owner->owner_->observe_reply_debug(ticket, code))
                std::fputs("native reply diagnostic receipt is stale\n", stderr);
            // Preserve the original acceptance, even if the optional log failed.
            auto accepted = std::exchange(owner->debug_reply_, {});
            if (!accepted)
                std::terminate(); // exactly one physical completion
            owner->complete<Reply>(*transfer::move(accepted));
        }
    };
    void start_reply_debug(DialogueTicket ticket, std::string turn, std::string body,
                           Reply::Result accepted) {
        static const auto blueprint =
            flux_foundry::make_blueprint<ReplyDebugJob, RefreshFlowError>() |
            ff_static::await_inline<ReplyDebugAwaitable>() | flux_foundry::end();
        auto acceptance = std::holds_alternative<OutboxAccepted>(accepted)
                              ? model::human_debug::ReplyAcceptance::outbox
                              : model::human_debug::ReplyAcceptance::stream;
        debug_reply_.emplace(transfer::move(accepted));
        ReplyDebugReceiver receiver{this, ticket};
        auto runner = flux_foundry::make_runner_view(blueprint, receiver);
        if (!runner(ReplyDebugJob{loop_, transfer::move(turn), transfer::move(body), acceptance}))
            receiver.emplace(flux_foundry::error_t<RefreshFlowError>{RefreshFlowError{UV_ENOMEM}});
    }
    std::pair<ir::ToolBatch, std::string> compact_tools() const {
        if (tool_port_ && tool_port_->tools_enabled()) {
            auto tools = tool_port_->frozen_tools();
            if (tools && !ir::tool_definitions(&tools).empty())
                return {transfer::move(tools), tool_port_->tool_choice()};
        }
        if (recipe_ && recipe_->tools_enabled && recipe_->frozen_tools &&
            !ir::tool_definitions(&recipe_->frozen_tools).empty())
            return {recipe_->frozen_tools, recipe_->surface.policy.tool_choice};
        return {{}, "none"};
    }
    void run_control(ResidentControlWork input) {
        std::visit(
            [this](auto value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, CatalogueControlInput>) {
                    if (auto* confirm = std::get_if<DialogueConfirmSelection>(&value);
                        confirm && confirm->handoff && !confirm->handoff->frozen_tools) {
                        auto surface = compact_tools();
                        lease::access::make_rw(confirm->handoff->frozen_tools)
                            .assign(std::exchange(surface.first, {}));
                        confirm->handoff->tool_choice.assign(transfer::move(surface).second);
                    }
                    consume(std::visit(
                        [this](auto request) { return owner_->control(transfer::move(request)); },
                        transfer::move(value)));
                } else if constexpr (std::is_same_v<T, DialogueCompactInput>) {
                    if (!value.frozen_tools) {
                        auto surface = compact_tools();
                        lease::access::make_rw(value.frozen_tools)
                            .assign(std::exchange(surface.first, {}));
                        value.tool_choice.assign(transfer::move(surface).second);
                    }
                    consume(owner_->compact(transfer::move(value)));
                } else if constexpr (std::is_same_v<T, model::PaidHeartbeat>)
                    consume(owner_->paid_heartbeat(transfer::move(value)));
                else if constexpr (std::is_same_v<T, IdentityPromptRead>)
                    control_result(value);
                else if constexpr (std::is_same_v<T, IdentityPromptWait>) {
                    identity_wait_.emplace(value);
                    watch_fd(value.fd);
                } else if constexpr (std::is_same_v<T, ResetOfferRequest>) {
                    if (value.fresh)
                        if (auto refusal = owner_->cancel_reset_offer())
                            return control_result(ResetOfferObserved{*transfer::move(refusal)});
                    control_result(ResetOfferObserved{owner_->offer_reset(value.clear_personal)});
                } else if constexpr (std::is_same_v<T, ResetDiscardRequest>)
                    control_result(ResetDiscarded{owner_->cancel_reset_offer()});
                else if constexpr (std::is_same_v<T, RefreshSourceReadRequest>)
                    start_refresh(transfer::move(value));
                else {
                    auto step = owner_->reset(transfer::move(value));
                    if (std::holds_alternative<DialogueFault>(step))
                        control_result(
                            ResetAdmissionRefused{std::get<DialogueFault>(transfer::move(step))});
                    else
                        consume(transfer::move(step));
                }
            },
            transfer::move(input));
    }
    Enqueue catalogue(ResidentControlWork input, CatalogueControlDone done) noexcept {
        if (!on_owner() || poisoned_ || catalogue_join_)
            return Enqueue::closed;
        if (active_ || pending_ || waiting_ || identity_wait_ || catalogue_done_ || side_ ||
            paid_cancel_)
            return Enqueue::full;
        if (!done || !transfer::inspect(&input, [this](auto const* value) {
                using T = std::decay_t<decltype(*value)>;
                if constexpr (std::is_same_v<T, CatalogueControlInput>)
                    return transfer::inspect(value, [this](auto const* request) {
                        if constexpr (requires { request->generation; })
                            return request->generation == catalogue_generation_;
                        else if constexpr (std::is_same_v<std::decay_t<decltype(*request)>,
                                                          DialogueCatalogueRefreshRequest>)
                            return request->candidate.expected_generation == catalogue_generation_;
                        else
                            return true; // domain checks exact advice
                    });
                else if constexpr (std::is_same_v<T, DialogueCompactInput>)
                    return value->generation == catalogue_generation_;
                else if constexpr (std::is_same_v<T, model::PaidHeartbeat>)
                    return value->key.anchor.catalogue == catalogue_generation_;
                else
                    return std::is_same_v<T, IdentityPromptRead> ||
                           std::is_same_v<T, ResetOfferRequest> ||
                           std::is_same_v<T, ResetDiscardRequest> ||
                           std::is_same_v<
                               T, RefreshSourceReadRequest>; // other actions are continuations
            }))
            return Enqueue::invalid;
        // The reservation persists through every continuation. A shutdown
        // waits for the whole admitted transaction, not the first receipt.
        lease::access::make_rw(catalogue_done_).assign(transfer::move(done));
        run_control(transfer::move(input));
        return Enqueue::queued;
    }
    Enqueue cancel_paid(
        model::PaidHeartbeatCancel value,
        std::function<void(std::optional<model::PaidHeartbeatCancelReceipt>)> done) noexcept {
        if (!on_owner() || poisoned_)
            return Enqueue::closed;
        if (paid_cancel_)
            return Enqueue::full;
        if (!done || !catalogue_done_ || !waiting_ ||
            waiting_->ticket.operation != DialogueOperation::paid_heartbeat)
            return Enqueue::invalid;
        auto opened = owner_->begin_paid_cancel(transfer::move(value));
        if (!opened.status)
            return opened.status.code == model::PollCode::busy ? Enqueue::full : Enqueue::invalid;
        paid_cancel_.emplace(PaidCancelWatch{opened.ticket, opened.fd, transfer::move(done)});
        if (opened.fd == waiting_->fd || (identity_wait_ && opened.fd == identity_wait_->fd) ||
            (side_wait_ && opened.fd == side_wait_->fd))
            finish_paid_cancel({});
        else
            watch_fd(opened.fd);
        return Enqueue::queued;
    }
    DialogueHotCancel cancel_hot_compact(model::budget::PaidHotCompact permit) noexcept {
        if (!on_owner())
            return DialogueHotCancel::wrong_owner;
        if (!owner_ || poisoned_ || !catalogue_done_)
            return DialogueHotCancel::stale;
        return owner_->cancel_hot_compact(transfer::move(permit));
    }
    std::optional<channel::UserRoute> invocation_route(std::string turn) const {
        if (!on_owner() || !active_ || !active_->invoking_tool || !active_->tools_admitted ||
            active_->lease.turn_id != turn)
            return {};
        return active_->opening_route;
    }
    std::variant<ModelObservation, DialogueFault> inspect_model() const {
        if (!on_owner())
            return DialogueFault{DialogueCode::wrong_owner};
        if (!owner_ || poisoned_ || unresolved_control_)
            return DialogueFault{DialogueCode::settings_unobserved};
        return owner_->inspect_model(catalogue_generation_);
    }
    history::TableFrozenSpan diagnostic_history() const {
        if (!on_owner())
            return {{history::TableCode::wrong_owner, "diagnostic owner unavailable"}};
        return owner_->diagnostic_history();
    }
    std::variant<DialogueStatus, DialogueFault> status() const {
        if (!on_owner())
            return DialogueFault{DialogueCode::wrong_owner};
        auto result = owner_->status();
        if (auto* value = std::get_if<DialogueStatus>(&result); value && recipe_)
            value->history_timezone.emplace(recipe_->archive_timezone);
        if (auto* value = std::get_if<DialogueStatus>(&result);
            value && (poisoned_ || unresolved_control_ || (!recipe_ && !selection_absent_)))
            value->activity.assign("faulted");
        return result;
    }
    std::optional<bool> prompt_log(std::optional<bool> setting) noexcept {
        if (!on_owner() || active_ || pending_ || waiting_ || identity_wait_ || catalogue_done_ ||
            side_)
            return {};
        return owner_->prompt_log(setting);
    }
    bool retire_reset_offer() noexcept {
        return on_owner() && !active_ && !pending_ && !waiting_ && !identity_wait_ &&
               !catalogue_done_ && !side_ && !owner_->cancel_reset_offer();
    }
    Enqueue capture_text_endpoint(model::HostTextEndpointQuery query,
                                  TextCaptureDone done) noexcept {
        if (!on_owner() || poisoned_ || catalogue_join_)
            return Enqueue::closed;
        if (!done)
            return Enqueue::invalid;
        if (active_ && active_->invoking_tool && active_->tools_admitted && pending_ &&
            std::holds_alternative<Request<Invoke>>(*pending_)) {
            if (tool_capture_ || waiting_ || identity_wait_ || catalogue_done_ || side_ ||
                paid_cancel_)
                return Enqueue::full;
            auto opened = owner_->begin_tool_capture(transfer::move(query));
            if (!opened.status)
                return opened.status.code == model::PollCode::busy ? Enqueue::full
                                                                   : Enqueue::invalid;
            tool_capture_.emplace(ToolCaptureWatch{opened.ticket, opened.fd, transfer::move(done)});
            watch_fd(opened.fd);
            return Enqueue::queued;
        }
        if (active_ || pending_ || waiting_ || identity_wait_ || catalogue_done_ || side_ ||
            paid_cancel_)
            return Enqueue::full;
        // Use the control watch and shutdown reservation. Release it before the
        // client starts measurement from the capture callback.
        auto reply = ff_static::bind_once(
            [](auto done, CatalogueControlResult value,
               DialogueEpochResult) -> CatalogueControlProgress {
                return DialogueControlPublication{
                    KeepDialogueRecipe{},
                    {},
                    ff_static::bind_once(
                        [](auto complete, auto result, std::optional<DialogueCode> error) {
                            if (error)
                                return complete(DialogueFault{*error});
                            complete(transfer::move(result));
                        },
                        transfer::move(done), capture_result(transfer::move(value)))};
            },
            transfer::move(done));
        lease::access::make_rw(catalogue_done_).assign(CatalogueControlDone{transfer::move(reply)});
        consume(owner_->capture_text_endpoint(transfer::move(query)));
        return Enqueue::queued;
    }
    static TextCaptureResult capture_result(CatalogueControlResult value) {
        if (std::holds_alternative<Fault>(value))
            return std::get<Fault>(transfer::move(value));
        if (std::holds_alternative<DialogueStep>(value)) {
            auto step = std::get<DialogueStep>(transfer::move(value));
            if (std::holds_alternative<DialogueFault>(step))
                return std::get<DialogueFault>(transfer::move(step));
            if (std::holds_alternative<DialogueControlReceipt>(step)) {
                auto receipt = std::get<DialogueControlReceipt>(transfer::move(step));
                if (std::holds_alternative<model::HostTextEndpointReceipt>(receipt.value))
                    return std::get<model::HostTextEndpointReceipt>(transfer::move(receipt).value);
            }
        }
        return DialogueFault{DialogueCode::invariant};
    }
    Enqueue isolated_text(IsolatedText input, TextOperation operation, TextRunDone done) noexcept {
        if (!on_owner() || poisoned_ || catalogue_join_)
            return Enqueue::closed;
        if (!done)
            return Enqueue::invalid;
        if (identity_wait_ || catalogue_done_ || side_ || paid_cancel_ || tool_capture_)
            return Enqueue::full;
        side_.emplace(Side{
            {},
            {},
            [operation, done = transfer::move(done)](DialogueSideReceipt receipt) {
                if (std::holds_alternative<Fault>(receipt))
                    return done(std::get<Fault>(transfer::move(receipt)));
                if (auto* step = std::get_if<DialogueStep>(&receipt)) {
                    if (auto* error = std::get_if<DialogueFault>(step))
                        return done(TextFailure{model::Extent::not_submitted, diagnostic(&*error)});
                    if (std::holds_alternative<DialogueTurn>(*step))
                        return done(
                            detach_text(operation, std::get<DialogueTurn>(std::get<DialogueStep>(
                                                       transfer::move(receipt)))));
                }
                done(TextFailure{model::Extent::unknown, invariant_diagnostic()});
            },
            {},
            true});
        consume_side(owner_->isolated_text(transfer::move(input), operation));
        return Enqueue::queued;
    }
    Enqueue begin_side(DialogueTextDelivery input, DialogueSideDone done) noexcept {
        if (!on_owner() || poisoned_ || catalogue_join_)
            return Enqueue::closed;
        if (catalogue_done_ || identity_wait_ || side_)
            return Enqueue::full;
        if (!done || input.binding.empty() || input.message.empty() || input.text.empty())
            return Enqueue::invalid;
        if (!recipe_) {
            if (selection_absent_)
                done(DialogueSideNoModel{});
            else
                done(DialogueStep{DialogueFault{DialogueCode::settings_unobserved}});
            return Enqueue::queued;
        }
        auto now = dialogue_timestamp();
        if (!now) {
            done(DialogueStep{DialogueFault{DialogueCode::invariant}});
            return Enqueue::queued;
        }
        auto epoch = owner_->side_epoch();
        if (std::holds_alternative<DialogueFault>(epoch)) {
            done(DialogueStep{std::get<DialogueFault>(transfer::move(epoch))});
            return Enqueue::queued;
        }
        auto observed = std::get<prompt::EpochObservation>(transfer::move(epoch));
        auto policy = recipe_->policy;
        policy.timestamp.assign(*now);

        wire_json::replace(&side_event_, route_event(input.message, input.side_route.value_or(
                                                                        channel::UserRoute{})));
        wire_json::put(&side_event_, "turn_kind", "btw");
        events_.fire("turn.start", side_event_);
        side_.emplace(Side{std::exchange(input.binding, {}), input.message, transfer::move(done)});
        auto turn = input.message;
        auto response = turn + "-assistant";
        auto surface = recipe_->surface;
        const auto mounted = tool_port_ && tool_port_->tools_enabled();
        auto tools = mounted ? tool_port_->frozen_tools() : recipe_->frozen_tools;
        if (mounted)
            surface.policy.tool_choice.assign(tool_port_->tool_choice());
        bool enabled = bool(tools);
        auto contributions = observed.cold()
                                 ? (recipe_->persisted_identity && enabled
                                        ? prompt::with_tool_authors(recipe_->cold, tool_guidance())
                                        : recipe_->cold)
                                 : recipe_->warm;
        consume_side(owner_->begin({transfer::move(turn),
                                    std::exchange(input.message, {}),
                                    std::exchange(input.text, {}),
                                    *transfer::move(now),
                                    transfer::move(response),
                                    "resident-human-side",
                                    transfer::move(observed),
                                    transfer::move(contributions),
                                    prompt::RuntimePlacement::history,
                                    transfer::move(policy),
                                    transfer::move(surface),
                                    recipe_->limits,
                                    recipe_->timeout_ms,
                                    recipe_->stream,
                                    true,
                                    false,
                                    {},
                                    transfer::move(tools),
                                    enabled}));
        return Enqueue::queued;
    }
    bool stop_side(std::string binding, std::string message) noexcept {
        if (!on_owner() || !side_ || side_->private_output || side_->binding != binding ||
            side_->message != message)
            return false;
        if (side_->batch) {
            side_->cancelled = true;
            tool_port_->interrupt_turn(side_->tool_scope);
            return true;
        }
        return side_wait_ && !owner_->stop(side_wait_->ticket);
    }
    bool maintenance_notice(channel::UserRoute route, std::function<void(bool)> done) noexcept {
        return on_owner() && output_.sink && !active_ && !pending_ && !side_ && !catalogue_done_ &&
               output_.sink->maintenance_notice(transfer::move(route), transfer::move(done));
    }
    CacheNoticeSubmission cache_notice(channel::UserRoute route, CacheNoticeProjection value,
                                       std::function<void(bool)> done) noexcept {
        if (!on_owner() || !output_.sink || !done)
            return CacheNoticeSubmission::absent;
        if (std::holds_alternative<CacheNoticeCard>(value) &&
            (active_ || pending_ || side_ || catalogue_done_))
            return CacheNoticeSubmission::absent;
        // Withdrawal is a physical retirement obligation, even during a new turn.
        return output_.sink->cache_notice(transfer::move(route), transfer::move(value),
                                          transfer::move(done));
    }
    CacheNoticeSubmission cache_hot_result(channel::UserRoute route, CacheHotResult value,
                                           std::optional<CompactProposalDraft> proposal,
                                           std::function<void(bool)> done) noexcept {
        if (!on_owner() || !output_.sink || !done || active_ || pending_ || side_ ||
            catalogue_done_)
            return CacheNoticeSubmission::absent;
        return output_.sink->cache_hot_result(transfer::move(route), transfer::move(value),
                                              transfer::move(proposal), transfer::move(done));
    }
    void quiesce(std::function<void()> joined) noexcept {
        if (!on_owner() || !joined)
            return;
        output_.sink->quiesce();
        auto after = ff_static::bind_once(
            [this](auto held) {
                if (tool_port_)
                    tool_port_->quiesce(transfer::move(held));
                else
                    transfer::move(held)();
            },
            transfer::move(joined));
        if (!catalogue_done_ && !(side_ && (side_->batch || side_wait_)))
            return after();
        lease::access::make_rw(catalogue_join_)
            .assign(std::function<void()>{transfer::move(after)});
        if (side_ && side_->batch)
            (void)stop_side(side_->binding, side_->message);
        else if (side_ && side_wait_) {
            if (auto error = owner_->stop(side_wait_->ticket))
                side_->stop_failure.emplace(failure(&*error, Extent::uncertain));
        }
    }
    Enqueue submit(Effect effect) noexcept {
        if (!on_owner())
            return Enqueue::closed;
        if (catalogue_done_ || identity_wait_ || pending_ || paid_cancel_ ||
            (waiting_ && !poisoned_))
            return Enqueue::full;
        auto ticket =
            transfer::inspect(&effect, [](auto const* request) { return request->ticket; });
        if (!ticket.sequence || !ticket.owner.generation || ticket.sequence <= last_sequence_)
            return Enqueue::duplicate;
        if (active_ && !same(&active_->lease, &ticket.owner))
            return Enqueue::invalid;
        if (!active_ && !std::holds_alternative<Request<Open>>(effect) &&
            !std::holds_alternative<Request<OpenBackground>>(effect))
            return Enqueue::invalid;
        last_sequence_ = ticket.sequence;
        pending_.emplace(transfer::move(effect));
        if (poisoned_) {
            fault_pending(
                {FaultKind::unavailable, Extent::uncertain, "native dialogue owner faulted"});
            return Enqueue::queued;
        }
        if (auto* open = std::get_if<Request<Open>>(&*pending_)) {
            if (active_)
                fault_pending({FaultKind::stale, Extent::not_applied, "existing native record"});
            else
                begin(&*open);
        } else if (auto* background = std::get_if<Request<OpenBackground>>(&*pending_)) {
            if (active_)
                fault_pending({FaultKind::stale, Extent::not_applied, "existing native record"});
            else
                begin_observation(std::exchange(background->input.opening, {}),
                                  background->ticket.owner);
        } else if (std::holds_alternative<Request<CloseTurn>>(*pending_)) {
            // A failed or interrupted model round can have a committed Compact
            // proposal too. Retry its staged owner data before final closure.
            auto admitted =
                active_ ? output_.sink->retry_compact_proposals(
                              active_->binding, active_->message,
                              [this, ticket = std::get<Request<CloseTurn>>(*pending_).ticket] {
                                  if (pending_) {
                                      auto* work = std::get_if<Request<CloseTurn>>(&*pending_);
                                      if (work && same(&work->ticket, &ticket))
                                          continue_close();
                                  }
                              })
                        : Enqueue::invalid;
            if (admitted != Enqueue::queued)
                continue_close();
        } else if (!active_)
            fault_pending({FaultKind::stale, Extent::not_applied, "no native record"});
        else if (auto* preflight = std::get_if<Request<Preflight>>(&*pending_)) {
            const bool finalizing = preflight->input.mode == RoundMode::finalization;
            if (auto* opened = std::get_if<DialogueOpened>(&active_->boundary)) {
                preflight_fence(opened->ticket, finalizing, false);
            } else if (auto* prepared = std::get_if<DialoguePrepared>(&active_->boundary))
                consume(owner_->preflight(prepared->ticket, finalizing));
            else if (auto* settled = std::get_if<DialogueCloseReady>(&active_->boundary);
                     settled && settled->batch_round && settled->round_point) {
                const bool manual =
                    active_->lease.kind == TurnKind::chat && !active_->stop_latched &&
                    output_.sink->compact_pending(active_->binding, active_->message);
                ++active_->round_index;
                preflight_fence(settled->ticket, finalizing, manual);
            } else
                fault_pending({FaultKind::stale, Extent::not_applied,
                               "no exact native opening or sealed batch"});
        } else if (auto* interject = std::get_if<Request<Interject>>(&*pending_)) {
            auto ticket_opt = [this]() -> std::optional<DialogueTicket> {
                if (auto* opened = std::get_if<DialogueOpened>(&active_->boundary))
                    return opened->ticket;
                if (auto* prepared = std::get_if<DialoguePrepared>(&active_->boundary))
                    return prepared->ticket;
                if (auto* settled = std::get_if<DialogueCloseReady>(&active_->boundary);
                    settled && settled->batch_round && settled->round_point)
                    return settled->ticket;
                return {};
            }();
            auto now = dialogue_timestamp();
            if (!ticket_opt || !now || interject->input.prefix.empty())
                fault_pending({FaultKind::stale, Extent::not_applied,
                               "no exact native interjection boundary"});
            else {
                std::vector<DialogueClarification> values;
                values.reserve(interject->input.prefix.size());
                for (auto item = interject->input.prefix.cbegin();
                     item != interject->input.prefix.cend(); ++item)
                    values.push_back(
                        {item->message_id, item->text ? *item->text : std::string{}, *now});
                auto count = values.size();
                auto clarified =
                    owner_->clarify(*ticket_opt, transfer::move(values), *transfer::move(now));
                if (auto* error = std::get_if<DialogueFault>(&clarified)) {
                    auto mapped = failure(&*error, Extent::not_applied);
                    diagnose(&*error);
                    fault_pending(transfer::move(mapped));
                } else {
                    if (std::get<DialogueClarified>(clarified).changed)
                        for (auto item = interject->input.prefix.cbegin();
                             item != interject->input.prefix.cend(); ++item)
                            input_admitted(item->message_id);
                    complete<Interject>(Merged{count});
                }
            }
        } else if (auto* compact = std::get_if<Request<Compact>>(&*pending_)) {
            auto* needed = std::get_if<DialogueNeedsCompact>(&active_->boundary);
            if (!needed || !auto_profile_ || !recipe_ ||
                needed->target != compact->input.budget.target_input_budget ||
                needed->reserved != compact->input.budget.reserved_output_tokens)
                return fault_pending({FaultKind::stale, Extent::not_applied,
                                      "no exact native compact admission"}),
                       Enqueue::queued;
            if (compact->input.limit_reached)
                consume(owner_->refuse_active_compact(needed->ticket,
                                                      DialogueFault{DialogueCode::exhausted}));
            else {
                auto_cancelled_ = false;
                auto_profile_step(auto_profile_(IdentityPromptRead{}));
            }
        } else if (std::holds_alternative<Request<Generate>>(*pending_)) {
            auto* prepared = std::get_if<DialoguePrepared>(&active_->boundary);
            if (prepared) {
                wire_json::put(&turn_event_, "round", active_->round_index + 1);
                consume(owner_->submit(prepared->ticket));
            } else
                fault_pending(
                    {FaultKind::stale, Extent::not_applied, "no exact native preparation"});
        } else if (auto* accept = std::get_if<Request<Accept>>(&*pending_)) {
            auto* draft = std::get_if<DialogueDraft>(&active_->boundary);
            const bool finalizing = accept->input.mode == RoundMode::finalization;
            if (draft && accept->input.draft.value == draft->ticket.sequence)
                consume(owner_->accept(draft->ticket, finalizing,
                                       finalizing ? fallback_reply() : std::string{}));
            else
                fault_pending({FaultKind::stale, Extent::not_applied, "no exact native draft"});
        } else if (auto* present = std::get_if<Request<PresentUpdate>>(&*pending_)) {
            auto const* text = &present->input.text;
            if (!active_->batch || !active_->batch->mid_text ||
                text->value != active_->batch->mid_text->value ||
                text->source.response != active_->batch->mid_text->source.response ||
                text->source.bytes != active_->batch->mid_text->source.bytes)
                fault_pending(
                    {FaultKind::stale, Extent::not_applied, "no exact native mid-text update"});
            else {
                std::string body;
                body.reserve(text->source.bytes);
                for (auto part = text->source.response->message.parts.begin();
                     part != text->source.response->message.parts.end(); ++part)
                    if (auto* segment = std::get_if<ir::Text>(&*part))
                        body += segment->text;
                active_->batch->mid_text.reset();
                if (body.size() != text->source.bytes)
                    fault_pending(
                        {FaultKind::schema, Extent::not_applied, "native mid-text extent changed"});
                else if (!output_.sink->finish_tool_message(
                             {active_->binding, active_->message, transfer::move(body)}))
                    fault_pending({FaultKind::outbox_rejected, Extent::not_applied,
                                   "native tool message presentation rejected"});
                else
                    complete<PresentUpdate>(UpdatePresented{});
            }
        } else if (auto* invoke = std::get_if<Request<Invoke>>(&*pending_)) {
            auto const* pos = &invoke->input.position;
            if (!tool_port_ || !active_->batch ||
                invoke->input.batch.value != active_->batch->batch_id ||
                pos->index != active_->batch->recorded ||
                pos->count != active_->batch->calls.size() ||
                pos->index >= active_->batch->calls.size() ||
                active_->batch->calls[pos->index].call_id != invoke->input.id.value)
                fault_pending({FaultKind::stale, Extent::not_applied, "no exact native tool call"});
            else {
                auto const* locator = &active_->batch->calls[pos->index];
                if (locator->part_index >= active_->batch->response->message.parts.size() ||
                    !std::holds_alternative<ir::ToolCall>(
                        active_->batch->response->message.parts[locator->part_index]))
                    fault_pending({FaultKind::schema, Extent::not_applied,
                                   "native tool call locator invalid"});
                else {
                    submit_tool(invoke->ticket, locator->part_index, *pos, {});
                }
            }
        } else if (auto* seal = std::get_if<Request<SealRound>>(&*pending_)) {
            if (std::holds_alternative<AnswerRound>(seal->input.round)) {
                auto* closing = std::get_if<DialogueCloseReady>(&active_->boundary);
                if (closing && closing->accepted && !closing->round_point && !closing->batch_round)
                    consume(owner_->seal_round(closing->ticket));
                else
                    fault_pending({FaultKind::stale, Extent::not_applied,
                                   "no exact accepted native answer round"});
            } else {
                auto ref = std::get<BatchRef>(seal->input.round);
                auto* recorded = std::get_if<DialogueToolRecorded>(&active_->boundary);
                if (recorded && recorded->remaining == 0 && active_->batch &&
                    ref.value == active_->batch->batch_id &&
                    active_->batch->recorded == active_->batch->calls.size())
                    consume(owner_->seal_round(recorded->ticket));
                else
                    fault_pending({FaultKind::stale, Extent::not_applied,
                                   "no exact completed native tool batch"});
            }
        } else if (auto* reply = std::get_if<Request<Reply>>(&*pending_)) {
            auto* closing = std::get_if<DialogueCloseReady>(&active_->boundary);
            auto* text = &reply->input.text;
            if (!closing || !closing->round_point || !active_->text ||
                text->value != active_->text->value ||
                text->source.response != active_->text->source.response ||
                text->source.bytes != active_->text->source.bytes)
                fault_pending(
                    {FaultKind::stale, Extent::not_applied, "no exact sealed native answer"});
            else {
                auto ticket = std::get<Request<Reply>>(*pending_).ticket;
                auto admitted = output_.sink->retry_compact_proposals(
                    active_->binding, active_->message,
                    [this, ticket] { deliver_sealed_reply(ticket); });
                if (admitted != Enqueue::queued)
                    deliver_sealed_reply(ticket);
            }
        } else
            fault_pending({FaultKind::unsupported, Extent::not_applied,
                           "human text owner does not accept this effect"});
        return Enqueue::queued;
    }
    void cancel_generation(Ticket ticket) noexcept {
        if (!on_owner() || !pending_)
            return;
        if (auto* work = std::get_if<Request<Compact>>(&*pending_);
            work && same(&work->ticket, &ticket)) {
            if (identity_wait_)
                auto_cancelled_ = true;
            return;
        }
        if (!waiting_)
            return;
        auto* work = std::get_if<Request<Generate>>(&*pending_);
        if (work && same(&work->ticket, &ticket))
            if (auto error = owner_->stop(waiting_->ticket))
                diagnose(&*error);
    }
    void stop_latched(Lease lease) noexcept {
        if (!on_owner() || !active_ || !same(&active_->lease, &lease))
            return;
        active_->stop_latched = true;
        if (tool_port_)
            tool_port_->interrupt_turn(lease.turn_id);
    }
    DialogueTextDetach detach_sink() noexcept {
        if (!on_owner())
            return {{false, DialogueFault{DialogueCode::wrong_owner}}, {}};
        if (tool_capture_ || catalogue_done_ || identity_wait_ || compact_stage_receipt_ || side_ ||
            side_wait_ || paid_cancel_ || (active_ && active_->invoking_tool) ||
            (pending_ && std::holds_alternative<Request<Reply>>(*pending_)))
            return {{false, DialogueFault{DialogueCode::busy}}, {}};
        // No watched operation can be silently discarded during a normal stop.
        int watch_failure = 0;
        for (auto watch = watches_.begin(); watch != watches_.end(); ++watch) {
            if (!*watch)
                continue;
            if (auto code = uv_poll_stop(&(*watch)->handle); code)
                watch_failure = code;
            auto* detached = watch->release();
            uv_close(interop::uv_handle(&detached->handle), [](uv_handle_t* handle) {
                std::unique_ptr<Watch> retired(static_cast<Watch*>(uv_handle_get_data(handle)));
            });
        }
        // If a physical watch failed, the explicit close remains unconfirmed.
        // Destroy the domain on its owning thread: lane destructors join actual
        // admitted work, but this does not invent a logical closure or replay it.
        end_event("interrupted");
        active_.reset();
        waiting_.reset();
        pending_.reset();
        auto receipt = owner_->close();
        if ((watch_failure || side_watch_failed_) && receipt.closed) {
            receipt.closed = false;
            receipt.failure.emplace(DialogueFault{DialogueCode::invariant});
        }
        std::optional<DialogueTextDiagnostic> detached;
        if (receipt.failure) {
            detached.emplace(diagnostic(&*receipt.failure));
            output_.sink->diagnose(*detached);
            // The actual detached evidence survives SO retirement; do not
            // export a model-owned diagnostic frame pin in the close receipt.
            receipt.failure.emplace(DialogueFault{receipt.failure->code});
        }
        tool_port_.reset();
        recipe_.reset();
        owner_.reset();
        return {transfer::move(receipt), std::exchange(output_.sink, {}), transfer::move(detached),
                unresolved_control_};
    }
};
DialogueTextEffects::DialogueTextEffects() : impl_(std::make_unique<Impl>()) {}
DialogueTextEffects::~DialogueTextEffects() = default;
bool DialogueTextEffects::attach(uv_loop_s* loop, std::unique_ptr<DialogueOwner> owner,
                                 DialogueTextRecipe recipe,
                                 port::Owner<DialogueTextSink> sink) noexcept {
    auto generation = recipe.policy.generation;
    return impl_->attach(loop, transfer::move(owner), generation, transfer::move(recipe),
                         transfer::move(sink));
}
bool DialogueTextEffects::attach(uv_loop_s* loop, std::unique_ptr<DialogueOwner> owner,
                                 std::uint64_t generation, std::optional<DialogueTextRecipe> recipe,
                                 port::Owner<DialogueTextSink> sink) noexcept {
    return impl_->attach(loop, transfer::move(owner), generation, transfer::move(recipe),
                         transfer::move(sink));
}
lease::access::shared_access<DialogueTextEffects::Output const>
DialogueTextEffects::output() const {
    return impl_->output();
}
Enqueue DialogueTextEffects::catalogue(ResidentControlWork input,
                                       CatalogueControlDone done) noexcept {
    return impl_->catalogue(transfer::move(input), transfer::move(done));
}
Enqueue DialogueTextEffects::cancel_paid(
    model::PaidHeartbeatCancel value,
    std::function<void(std::optional<model::PaidHeartbeatCancelReceipt>)> done) noexcept {
    return impl_->cancel_paid(transfer::move(value), transfer::move(done));
}
DialogueHotCancel
DialogueTextEffects::cancel_hot_compact(model::budget::PaidHotCompact permit) noexcept {
    return impl_->cancel_hot_compact(transfer::move(permit));
}
std::optional<channel::UserRoute> DialogueTextEffects::invocation_route(std::string turn) const {
    return impl_->invocation_route(transfer::move(turn));
}
std::variant<ModelObservation, DialogueFault> DialogueTextEffects::inspect_model() const {
    return impl_->inspect_model();
}
history::TableFrozenSpan DialogueTextEffects::diagnostic_history() const {
    return impl_->diagnostic_history();
}
std::variant<DialogueStatus, DialogueFault> DialogueTextEffects::status() const {
    return impl_->status();
}
std::optional<bool> DialogueTextEffects::prompt_log(std::optional<bool> setting) noexcept {
    return impl_->prompt_log(setting);
}
bool DialogueTextEffects::retire_reset_offer() noexcept {
    return impl_->retire_reset_offer();
}
Enqueue DialogueTextEffects::capture_text_endpoint(model::HostTextEndpointQuery query,
                                                   TextCaptureDone done) noexcept {
    return impl_->capture_text_endpoint(transfer::move(query), transfer::move(done));
}
Enqueue DialogueTextEffects::isolated_text(IsolatedText input, TextOperation operation,
                                           TextRunDone done) noexcept {
    return impl_->isolated_text(transfer::move(input), operation, transfer::move(done));
}
Enqueue DialogueTextEffects::begin_side(DialogueTextDelivery input,
                                        DialogueSideDone done) noexcept {
    return impl_->begin_side(transfer::move(input), transfer::move(done));
}
bool DialogueTextEffects::stop_side(std::string binding, std::string message) noexcept {
    return impl_->stop_side(transfer::move(binding), transfer::move(message));
}
bool DialogueTextEffects::maintenance_notice(channel::UserRoute route,
                                             std::function<void(bool)> done) noexcept {
    return impl_->maintenance_notice(transfer::move(route), transfer::move(done));
}
CacheNoticeSubmission DialogueTextEffects::cache_notice(channel::UserRoute route,
                                                        CacheNoticeProjection value,
                                                        std::function<void(bool)> done) noexcept {
    return impl_->cache_notice(transfer::move(route), transfer::move(value), transfer::move(done));
}
CacheNoticeSubmission
DialogueTextEffects::cache_hot_result(channel::UserRoute route, CacheHotResult value,
                                      std::optional<CompactProposalDraft> proposal,
                                      std::function<void(bool)> done) noexcept {
    return impl_->cache_hot_result(transfer::move(route), transfer::move(value),
                                   transfer::move(proposal), transfer::move(done));
}
void DialogueTextEffects::quiesce(std::function<void()> joined) noexcept {
    impl_->quiesce(transfer::move(joined));
}
DialogueTextDetach DialogueTextEffects::detach_sink() noexcept {
    return impl_->detach_sink();
}
DialogueClose DialogueTextEffects::detach() noexcept {
    return detach_sink().dialogue;
}
bool DialogueTextEffects::bind_auto_profile(AutoProfilePort port) {
    return impl_->bind_auto_profile(transfer::move(port));
}
prompt::ToolGuidance DialogueTextEffects::tool_guidance() const {
    return impl_->tool_guidance();
}
void DialogueTextEffects::fire_core_event(std::string topic, ir::Json event) {
    impl_->fire_core_event(transfer::move(topic), transfer::move(event));
}
std::uint64_t DialogueTextEffects::subscribe_core_events(ObservationPort sink) {
    return impl_->subscribe_core_events(transfer::move(sink));
}
void DialogueTextEffects::unsubscribe_core_events(std::uint64_t id) {
    impl_->unsubscribe_core_events(id);
}
bool DialogueTextEffects::bind_failure_observer(TurnFailureObserver observer) {
    return impl_->bind_failure_observer(transfer::move(observer));
}
bool DialogueTextEffects::bind_tool_port(port::Owner<ToolExecutionPort> port) {
    return impl_->bind_tool_port(transfer::move(port));
}
bool DialogueTextEffects::supports_compaction() const noexcept {
    return impl_->supports_compaction();
}
Enqueue DialogueTextEffects::submit(Effect effect) noexcept {
    return impl_->submit(transfer::move(effect));
}
void DialogueTextEffects::cancel_generation(Ticket ticket) noexcept {
    impl_->cancel_generation(ticket);
}
void DialogueTextEffects::stop_latched(Lease lease) noexcept {
    impl_->stop_latched(lease);
}
}
