#include <openssl/rand.h>
#include "dialogue_effects.hpp"
#include "../model/budget_values.hpp"
#include "../execution/tool_activity.hpp"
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
#include <thread>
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
        self->result_.emplace(self->job_->source.read(
            [](HumanModelRefreshSource const& source) { return source.read(); }));
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<RefreshSourceAwaitable*>(request->data);
        self->job_.reset(); // retire cross-thread authority before resuming
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->result_)));
        else
            self->resume(async_result_type(flux_foundry::error_tag,
                                           RefreshFlowError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<HumanRefreshSourceRead, RefreshFlowError>;
    explicit RefreshSourceAwaitable(
        flux_foundry::result_t<RefreshReadJob, RefreshFlowError>&& input) noexcept {
        if (input.has_value())
            job_.emplace(std::move(input.value()));
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        work_.data = this;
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
        self->result_ = model::human_debug::reply(
            std::move(self->job_->turn), std::move(self->job_->text), self->job_->acceptance);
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
        flux_foundry::result_t<ReplyDebugJob, RefreshFlowError>&& input) noexcept {
        if (input.has_value())
            job_.emplace(std::move(input.value()));
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        work_.data = this;
        auto status = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
        if (status) {
            job_.reset();
            resume(async_result_type(flux_foundry::error_tag, RefreshFlowError{status}));
        }
        return 0;
    }
};
bool same(Lease const& a, Lease const& b) noexcept {
    return a.turn_id == b.turn_id && a.kind == b.kind && a.generation == b.generation;
}
bool same(Ticket const& a, Ticket const& b) noexcept {
    return same(a.owner, b.owner) && a.sequence == b.sequence;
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
Fault failure(DialogueFault const& value, Extent effect) {
    auto kind = FaultKind::unavailable;
    switch (value.code) {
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
    auto diagnostic = "native dialogue failure " + std::to_string(static_cast<int>(value.code));
    if (auto* model = std::get_if<model::Failure>(&value.evidence);
        model && !model->diagnostic.empty())
        diagnostic = model->diagnostic;
    return {kind, effect, std::move(diagnostic)};
}
DialogueTextDiagnostic diagnostic(DialogueFault const& value) {
    auto mapped = failure(value, Extent::uncertain);
    DialogueTextDiagnostic detached{value.code, mapped.kind, std::move(mapped.diagnostic)};
    if (auto* model = std::get_if<model::Failure>(&value.evidence)) {
        detached.model_kind = model->kind;
        detached.submission = model->extent;
        detached.http_status = model->http_status;
    }
    if (auto* storage = std::get_if<persistence::Failure>(&value.evidence))
        detached.storage = *storage;
    if (auto* checkpoint = std::get_if<MemoryCheckpointAdmission>(&value.evidence)) {
        detached.checkpoint = checkpoint->code;
        detached.storage = checkpoint->storage;
        detached.history = checkpoint->history.code;
        detached.cut = checkpoint->cut;
    }
    if (auto* history = std::get_if<history::TableOutcome>(&value.evidence))
        detached.history = history->code;
    return detached;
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
    for (auto const& part : value->message.parts)
        if (auto* text = std::get_if<ir::Text>(&part)) {
            if (text->text.size() > std::numeric_limits<std::size_t>::max() - count)
                return {};
            count += text->text.size();
        }
    return AcceptedText{std::move(value), count};
}
TextRunResult detach_text(TextOperation operation, DialogueTurn turn) {
    TextFailure error{turn.extent};
    error.cancelled = turn.cancelled;
    error.outstanding = turn.outstanding_stream.has_value();
    error.accounting = turn.accounting_failure;
    if (turn.cleanup)
        error.cleanup = diagnostic(*turn.cleanup);
    if (turn.persistence)
        error.persistence = diagnostic(*turn.persistence);
    const bool clean = !error.cancelled && !error.outstanding && !error.accounting &&
                       !error.cleanup && !error.persistence && turn.transient &&
                       !turn.memory_closed && !turn.history_opened && !turn.history_accepted &&
                       !turn.checkpoint;
    if (turn.failure) {
        error.primary = diagnostic(*turn.failure);
        if (auto* receipt = std::get_if<model::HostCataloguePrepared>(&turn.failure->evidence)) {
            error.catalogue = receipt->admission.code;
            error.policy = receipt->admission.result.decision.code;
            if (receipt->failure)
                error.primary =
                    diagnostic(DialogueFault{DialogueCode::model, std::move(*receipt->failure)});
            if (receipt->prepared) {
                auto const& plan = receipt->prepared->budget.count.plan;
                error.budget = plan.measured.code;
                // Only a valid, locally measured capacity refusal permits a smaller batch.
                if (clean && operation == TextOperation::measure &&
                    turn.extent == model::Extent::not_submitted && !turn.response && !turn.joined &&
                    turn.failure->code == DialogueCode::model && !receipt->failure &&
                    error.catalogue == model::HostCatalogCode::ok && receipt->admission.storage &&
                    error.policy == model::policy::Code::ok && plan.measured &&
                    plan.policy.count == model::budget::CountAction::local &&
                    plan.policy.admission && plan.policy.admission->compact_required)
                    return TextMeasurement{false, plan.measured.estimate};
            }
        }
        return error;
    }
    if (clean && operation == TextOperation::measure && turn.measured_input && !turn.response &&
        !turn.joined && turn.extent == model::Extent::not_submitted)
        return TextMeasurement{true, *turn.measured_input};
    if (clean && operation == TextOperation::generate && !turn.measured_input && turn.response &&
        turn.joined && turn.extent == model::Extent::submitted) {
        auto const& usage = turn.response->usage;
        auto finish = turn.response->finish_reason;
        if ((finish == ir::Finish::stop || finish == ir::Finish::length) &&
            usage.input_tokens >= 0 && usage.output_tokens >= 0 && std::isfinite(usage.cost) &&
            usage.cost >= 0) {
            // DialogueOwner has validated the part set. Return only visible text, in order.
            std::string visible;
            for (auto const& part : turn.response->message.parts)
                if (auto* text = std::get_if<ir::Text>(&part))
                    visible += text->text;
            return TextCompletion{std::move(visible), finish, usage.input_tokens,
                                  usage.output_tokens, usage.cost};
        }
    }
    if (!turn.cancelled && !error.cleanup && !error.persistence && !error.accounting)
        error.primary = diagnostic(DialogueFault{DialogueCode::invariant});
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
    struct RoundPreview final : HumanInterjection {
        InputAllowance allowance;
        model::budget::Size size{};
        bool invalid = false;
        void measure(ir::Message message) noexcept {
            auto measured = model::budget::measure_message(message);
            auto* value = std::get_if<model::budget::Size>(&measured);
            if (!value || model::budget::sum(size, *value))
                invalid = true;
        }
        bool observe(std::string body, std::optional<ir::SnapshotRef>) noexcept override {
            allowance.observation = body.size();
            ir::Message notice{};
            notice.parts.emplace_back(ir::Text{std::move(body)});
            measure(std::move(notice));
            return false;
        }
        bool publish(std::vector<std::string> messages) noexcept override {
            ir::Message merged{};
            allowance.messages = messages.size();
            for (auto& text : messages) {
                allowance.bytes += text.size();
                if (!merged.parts.empty())
                    merged.parts.emplace_back(ir::Text{"\n\n"});
                merged.parts.emplace_back(ir::Text{std::move(text)});
            }
            measure(std::move(merged));
            return false;
        }
    };
    struct RoundInput final : HumanInterjection {
        lease::access::exclusive_access<DialogueOwner> owner;
        DialogueTicket ticket;
        std::string prefix;
        InputAllowance allowance;
        std::optional<Fault> refusal;
        std::optional<DialogueFault> evidence;
        std::vector<std::string> admissions;
        void admitted(std::string id) noexcept override {
            admissions.push_back(std::move(id));
        }
        RoundInput(lease::access::exclusive_access<DialogueOwner> access, DialogueTicket point,
                   std::string key, InputAllowance limit)
            : owner(std::move(access)), ticket(point), prefix(std::move(key)), allowance(limit) {}
        bool observe(std::string body, std::optional<ir::SnapshotRef> capture) noexcept override {
            auto now = dialogue_timestamp();
            if (!now || body.empty() || body.size() > allowance.observation)
                return false;
            auto outcome = owner->clarify(
                ticket, {{prefix + "observation", std::move(body), *now, true, std::move(capture)}},
                *now);
            if (auto* error = std::get_if<DialogueFault>(&outcome)) {
                evidence.emplace(std::move(*error));
                return false;
            }
            return std::get<DialogueClarified>(outcome).changed;
        }
        bool publish(std::vector<std::string> messages) noexcept override {
            auto now = dialogue_timestamp();
            if (!now || messages.empty() || messages.size() > 64) {
                refusal = Fault{FaultKind::schema, Extent::not_applied,
                                "invalid native interjection batch"};
                return false;
            }
            // New arrivals during count must wait for their own budget.
            if (messages.size() > allowance.messages)
                return false;
            auto remaining = allowance.bytes;
            for (auto const& text : messages) {
                if (text.size() > remaining)
                    return false;
                remaining -= text.size();
            }
            std::vector<DialogueClarification> values;
            values.reserve(messages.size());
            for (auto& text : messages)
                values.push_back({prefix + std::to_string(values.size()), std::move(text), *now});
            auto outcome = owner->clarify(ticket, std::move(values), std::move(*now));
            if (auto* error = std::get_if<DialogueFault>(&outcome)) {
                refusal = failure(*error, Extent::not_applied);
                evidence.emplace(std::move(*error));
            } else if (!std::get<DialogueClarified>(outcome).changed)
                refusal = Fault{FaultKind::stale, Extent::not_applied,
                                "native interjection was not appended"};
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
        std::optional<TextRef> text;
        std::optional<ActiveBatch> batch;
        std::uint64_t round_index = 0, observed_calls = 0, tool_started_ns = 0;
        bool stop_latched = false;
        bool show_activity = false;
        bool invoking_tool = false;
        std::string last_tool_name, last_tool_summary;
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
    std::thread::id owner_thread_;
    std::unique_ptr<DialogueOwner> owner_;
    std::unique_ptr<DialogueTextSink> sink_;
    std::unique_ptr<ToolExecutionPort> tool_port_;
    TurnFailureObserver failure_observer_;
    CoreEvents events_;
    ir::Json turn_event_, tool_event_, side_event_;
    static ir::Json route_event(std::string id, channel::UserRoute route) {
        auto target = ir::Json::parse(route.reply_target, nullptr, false);
        // Non-JSON local destinations are opaque transport handles.
        if (!target.is_object())
            target = ir::Json::object();
        return {{"turn_id", std::move(id)},
                {"endpoint_id", std::move(route.endpoint)},
                {"scope_key", std::move(route.scope)},
                {"channel_kind", std::move(route.channel)},
                {"reply_target", std::move(target)}};
    }
    void input_admitted(std::string id) {
        if (turn_event_.is_null())
            return;
        auto reply = turn_event_["reply_target"].value("request_id", ir::Json(""));
        events_.fire("turn.input_admitted", {{"turn_id", turn_event_["turn_id"]},
                                             {"endpoint_id", turn_event_["endpoint_id"]},
                                             {"request_id", std::move(id)},
                                             {"reply_endpoint_id", turn_event_["endpoint_id"]},
                                             {"reply_request_id", std::move(reply)},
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
            facts["endpoint_id"] = *status->endpoint;
        if (status->active_model)
            facts["model_id"] = *status->active_model;
        if (status->effort)
            facts["effort"] = *status->effort;
        if (status->context_window)
            facts["context_window"] = *status->context_window;
        if (!status->usage)
            return facts;
        facts["successful_request_count"] = status->usage->total.successful_request_count;
        for (auto const& row : status->usage->by_endpoint) {
            if (row.endpoint_id != status->endpoint)
                continue;
            facts["latest_usage_reported"] = row.latest_usage_reported;
            facts["latest_provider_response_count"] = row.latest_provider_response_count;
            facts["latest_input_tokens"] = row.latest_input_tokens;
            facts["latest_output_tokens"] = row.latest_output_tokens;
            facts["input_tokens"] = row.input_tokens;
            if (row.input_tokens && std::ranges::find(row.reported_fields, "cached_input_tokens") !=
                                        row.reported_fields.end()) {
                facts["cached_input_tokens"] = row.cached_input_tokens;
                facts["cache_hit_rate"] = row.cache_hit_rate;
            }
            break;
        }
        return facts;
    }
    void end_event(std::string status) {
        if (turn_event_.is_null())
            return;
        turn_event_["status"] = std::move(status);
        events_.fire("turn.end", std::exchange(turn_event_, nullptr),
                     events_.observed() ? observed_model() : nullptr);
    }
    void tool_done(bool ok) {
        if (tool_event_.is_null())
            return;
        tool_event_["ok"] = ok;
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
    struct DeliveryPort {
        mutable lease::access::exclusive_access<Impl> owner;
    };
    DeliveryPort delivery_port_{lease::access::make_rw(*this)};
    lease::access::shared_access<DeliveryPort const> delivery_callback_ =
        lease::access::make_ro(std::as_const(delivery_port_));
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
        std::optional<Fault> stop_failure;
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
        return owner_ && owner_thread_ == std::this_thread::get_id();
    }
    template <class Op> void complete(Terminal<Op> value) {
        auto request = std::get<Request<Op>>(std::move(*pending_));
        pending_.reset();
        request.finish(std::move(value));
    }
    void diagnose(DialogueFault const& value) {
        sink_->diagnose(diagnostic(value));
    }
    Point point(DialoguePersistencePoint value) {
        if (auto* fault = std::get_if<DialogueFault>(&value)) {
            diagnose(std::move(*fault));
            return {Persistence::degraded};
        }
        // A queued round receipt is not a joined durable checkpoint.
        if (std::holds_alternative<DialogueRoundQueued>(value))
            return {Persistence::degraded};
        return {Persistence::saved};
    }
    void settle_sink(ExitKind kind, MemoryStatus memory, ClosePoint checkpoint,
                     std::optional<CloseDiagnostic> diagnostic = {},
                     std::optional<DialogueTurn> terminal = {}) {
        if (active_ && failure_observer_ &&
            (kind == ExitKind::aborted || diagnostic ||
             (terminal && ((!terminal->cancelled && terminal->failure) || terminal->cleanup ||
                           terminal->persistence)))) {
            TurnFailureEvidence evidence{memory, checkpoint, {}, {}, {}, {}, {}, false};
            if (terminal) {
                evidence.submission = terminal->extent;
                evidence.history_accepted = terminal->history_accepted;
                if (terminal->failure && !terminal->cancelled)
                    evidence.primary = failure_facts(bootstrap::diagnostic(*terminal->failure));
                if (terminal->cleanup)
                    evidence.cleanup = failure_facts(bootstrap::diagnostic(*terminal->cleanup));
                if (terminal->persistence)
                    evidence.persistence =
                        failure_facts(bootstrap::diagnostic(*terminal->persistence));
            }
            if (diagnostic)
                evidence.close_fault = diagnostic->kind;
            failure_observer_(std::move(evidence));
        }
        end_event(
            kind == ExitKind::interrupted ? "interrupted"
            : kind == ExitKind::completed && !diagnostic &&
                    !(terminal && (terminal->failure || terminal->cleanup || terminal->persistence))
                ? "success"
                : "failed");
        if (active_)
            sink_->settled({active_->binding, active_->message, kind, memory, checkpoint,
                            std::move(diagnostic), std::move(terminal)});
    }
    void fault_pending(Fault value) {
        tool_done(false);
        if (!pending_)
            return;
        auto request = std::move(*pending_);
        pending_.reset();
        std::visit(
            [&](auto call) {
                using Op = std::decay_t<decltype(call.input)>;
                if constexpr (std::is_same_v<Op, CloseTurn>) {
                    auto diagnostic = CloseDiagnostic{value.kind, value.diagnostic};
                    settle_sink(call.input.kind, MemoryStatus::unconfirmed, ClosePoint::unconfirmed,
                                diagnostic);
                    call.finish(CloseReceipt{CloseUnconfirmed{value.diagnostic},
                                             ClosePoint::unconfirmed, std::move(diagnostic)});
                } else
                    call.finish(std::move(value));
            },
            std::move(request));
    }
    void finish_catalogue(DialogueControlPublication publication) {
        catalogue_done_ = {};
        auto change = std::move(publication.recipe);
        std::optional<DialogueCode> publication_failure;
        if (publication.catalogue_generation) {
            if (catalogue_generation_ == std::numeric_limits<std::uint64_t>::max() ||
                *publication.catalogue_generation != catalogue_generation_ + 1)
                publication_failure = DialogueCode::invariant;
            else
                catalogue_generation_ = *publication.catalogue_generation;
        }
        if (auto* recipe = std::get_if<DialogueTextRecipe>(&change);
            recipe && recipe->policy.generation != catalogue_generation_)
            publication_failure = DialogueCode::invariant;
        if (publication_failure)
            change = UnresolvedDialogueRecipe{*publication_failure};
        if (auto* replacement = std::get_if<DialogueTextRecipe>(&change)) {
            recipe_ = std::move(*replacement);
            if (tool_port_) {
                if (auto tools = tool_port_->frozen_tools()) {
                    recipe_->frozen_tools = std::move(tools);
                    recipe_->tools_enabled = true;
                    recipe_->surface.policy.tool_choice = "auto";
                }
            }
            selection_absent_ = false;
        } else if (!std::holds_alternative<KeepDialogueRecipe>(change)) {
            recipe_.reset();
            selection_absent_ = std::holds_alternative<NoSelectedDialogueRecipe>(change);
            if (auto* unresolved = std::get_if<UnresolvedDialogueRecipe>(&change))
                unresolved_control_ = unresolved->code;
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
        auto next = catalogue_done_(std::move(outcome), owner_->epoch());
        if (auto* more = std::get_if<ResidentControlWork>(&next)) {
            if (failed) {
                poisoned_ = true;
                return finish_catalogue({DropDialogueRecipe{}, {}});
            }
            return run_control(std::move(*more));
        }
        finish_catalogue(std::get<DialogueControlPublication>(std::move(next)));
    }
    void io_fault(int status) {
        poisoned_ = true;
        Fault fault{FaultKind::transport, Extent::uncertain,
                    "native dialogue receipt watch: " + std::to_string(status)};
        if (catalogue_done_)
            return control_result(std::move(fault));
        fault_pending(std::move(fault));
    }
    void finish_side(DialogueSideReceipt result) {
        auto side = std::exchange(side_, {});
        if (!side)
            return;
        side_wait_.reset();
        if (!side->tool_scope.empty())
            tool_port_->end_turn(side->tool_scope);
        if (side->stop_failure)
            result = std::move(*side->stop_failure);
        if (!side->private_output && !side_event_.is_null()) {
            auto* step = std::get_if<DialogueStep>(&result);
            auto* terminal = step ? std::get_if<DialogueTurn>(step) : nullptr;
            side_event_["status"] =
                terminal && terminal->cancelled ? "interrupted"
                : terminal && !terminal->failure && !terminal->cleanup && !terminal->persistence
                    ? "success"
                    : "failed";
            events_.fire("turn.end", std::exchange(side_event_, nullptr));
        }
        side->done(std::move(result));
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
        pending->done(std::move(receipt));
    }
    void consume_paid_cancel() {
        if (!paid_cancel_)
            return;
        auto taken = owner_->take_paid_cancel(paid_cancel_->ticket);
        if (!taken.status)
            return finish_paid_cancel({});
        if (!taken.receipt)
            return watch_fd(paid_cancel_->fd);
        finish_paid_cancel(std::move(taken.receipt));
    }
    void finish_tool_capture(std::optional<model::HostTextEndpointReceipt> result) {
        auto capture = std::exchange(tool_capture_, {});
        if (!result) {
            poisoned_ = true;
            return capture->done(Fault{FaultKind::transport, Extent::not_applied,
                                       "Tool endpoint receipt unavailable."});
        }
        capture->done(std::move(*result));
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
    void close_side_batch(std::optional<Fault> failure = {}) {
        auto turn = std::exchange(side_->batch, {});
        auto ticket = *turn->side_batch;
        if (!side_->tool_scope.empty())
            tool_port_->seal_batch(side_->tool_scope);
        ++side_->round;
        auto step = owner_->resume_side(ticket, std::exchange(side_->results, {}),
                                        bool(failure) || side_->cancelled);
        if (failure)
            return finish_side(std::move(*failure));
        consume_side(std::move(step));
    }
    void submit_side_read() {
        if (side_->cancelled)
            return close_side_batch();
        auto& turn = *side_->batch;
        const auto index = side_->results.size();
        if (index == turn.side_calls.size())
            return close_side_batch();
        const auto& call =
            std::get<ir::ToolCall>(turn.response->message.parts[turn.side_calls[index].part_index]);
        ToolCallRequest request{
            side_->tool_scope, call.call_id, call.name,
            call.arguments,    side_->round, {index, turn.side_calls.size(), side_->sequence++}};
        request.read_only = true;
        auto admitted =
            tool_port_->submit_call(std::move(request), [this](ToolCallOutcome outcome) {
                if (auto* error = std::get_if<Fault>(&outcome))
                    return close_side_batch(std::move(*error));
                auto* result = std::get_if<ToolCallResult>(&outcome);
                if (!result)
                    return close_side_batch(Fault{FaultKind::schema, Extent::not_applied,
                                                  "side read cannot delegate a transform"});
                // Only the text belongs to the ephemeral projection. Discard delivery
                // custody so this read never gives the main turn permission to edit.
                auto value = std::move(result->result);
                value.context_delivery_json.reset();
                value.value.context_delivery.reset();
                if (!value.value.snapshot_refs.empty()) {
                    value.value.snapshot_refs.clear();
                    auto marker = value.value.content.rfind("\n[spilled snapshot_id=");
                    if (marker != std::string::npos)
                        value.value.content.resize(marker);
                    value.value.content += "\n[Side preview only. Request a smaller range.]";
                }
                result->settle(ToolFacetDeliveryAction::abort, [this, value = std::move(value)](
                                                                   bool ok) mutable {
                    if (!ok)
                        return close_side_batch(Fault{FaultKind::transport, Extent::uncertain,
                                                      "side read cleanup failed"});
                    side_->results.push_back(std::move(value));
                    submit_side_read();
                });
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
                    return finish_side(std::move(step));
                return finish_side(
                    Fault{FaultKind::unavailable, Extent::not_applied, "missing side read port"});
            }
            side_->batch.emplace(std::move(*turn));
            std::string body;
            for (auto const& part : side_->batch->response->message.parts)
                if (auto* text = std::get_if<ir::Text>(&part))
                    body += text->text;
            if (!body.empty() &&
                !sink_->finish_tool_message({side_->binding, side_->message, std::move(body)}))
                return close_side_batch(Fault{FaultKind::outbox_rejected, Extent::not_applied,
                                              "side tool message presentation rejected"});
            if (side_->tool_scope.empty()) {
                auto scope = "btw:" + side_->message;
                if (!tool_port_->begin_turn(scope))
                    return close_side_batch(Fault{FaultKind::unavailable, Extent::not_applied,
                                                  "side read scope refused"});
                side_->tool_scope = std::move(scope);
            }
            return submit_side_read();
        }
        if (auto* wait = std::get_if<DialogueWait>(&step)) {
            if (!side_)
                return;
            if (wait->delta) {
                if (!side_->private_output)
                    sink_->preview({side_->binding, side_->message, std::move(wait->delta->text)});
                wait->delta.reset();
            }
            side_wait_ = std::move(*wait);
            if ((waiting_ && waiting_->fd == side_wait_->fd) ||
                (identity_wait_ && identity_wait_->fd == side_wait_->fd))
                return watch_failed(side_wait_->fd, UV_EBUSY);
            return watch_fd(side_wait_->fd);
        }
        finish_side(std::move(step));
    }
    void watch(DialogueWait wait) {
        waiting_ = std::move(wait);
        if (side_wait_ && side_wait_->fd == waiting_->fd)
            return io_fault(UV_EBUSY);
        watch_fd(waiting_->fd);
    }
    void watch_fd(int fd) {
        auto existing = std::find_if(watches_.begin(), watches_.end(),
                                     [fd](auto const& item) { return item && item->fd == fd; });
        if (existing == watches_.end()) {
            existing = std::find_if(watches_.begin(), watches_.end(),
                                    [](auto const& item) { return !item; });
            if (existing == watches_.end())
                return watch_failed(fd, UV_ENOSPC);
            auto slot = std::unique_ptr<Watch>(new (std::nothrow) Watch);
            if (!slot)
                return watch_failed(fd, UV_ENOMEM);
            slot->owner = this;
            slot->fd = fd;
            int status = uv_poll_init(loop_, &slot->handle, fd);
            if (status)
                return watch_failed(fd, status);
            slot->handle.data = slot.get();
            *existing = std::move(slot);
        }
        auto status = uv_poll_start(
            &(*existing)->handle, UV_READABLE, [](uv_poll_t* handle, int status, int) {
                auto* watch = static_cast<Watch*>(handle->data);
                auto& self = *watch->owner;
                const auto fd = watch->fd;
                if (auto stopped = uv_poll_stop(handle); stopped)
                    return self.watch_failed(fd, stopped);
                if (status)
                    return self.watch_failed(fd, status);
                if (self.tool_capture_ && self.tool_capture_->fd == fd) {
                    auto taken = self.owner_->take_tool_capture(self.tool_capture_->ticket);
                    if (!taken.status)
                        return self.finish_tool_capture({});
                    if (!taken.receipt)
                        return self.watch_fd(fd);
                    return self.finish_tool_capture(std::move(taken.receipt));
                }
                if (self.paid_cancel_ && self.paid_cancel_->fd == fd)
                    return self.consume_paid_cancel();
                if (self.identity_wait_ && self.identity_wait_->fd == fd) {
                    auto wait = std::exchange(self.identity_wait_, {});
                    return self.profile_wake(IdentityPromptWake{*wait});
                }
                if (self.side_wait_ && self.side_wait_->fd == fd) {
                    auto wait = std::exchange(self.side_wait_, {});
                    return self.consume_side(self.owner_->advance(wait->ticket));
                }
                if (!self.waiting_ || self.waiting_->fd != fd)
                    return self.watch_failed(fd, UV_EINVAL);
                auto ticket = self.waiting_->ticket;
                self.waiting_.reset();
                self.consume(self.owner_->advance(ticket));
            });
        if (status)
            watch_failed(fd, status);
    }
    void save_boundary(DialogueStep step) {
        if (auto* opened = std::get_if<DialogueOpened>(&step))
            active_->boundary = std::move(*opened);
        else if (auto* prepared = std::get_if<DialoguePrepared>(&step))
            active_->boundary = std::move(*prepared);
        else if (auto* draft = std::get_if<DialogueDraft>(&step))
            active_->boundary = std::move(*draft);
        else if (auto* batch = std::get_if<DialogueAcceptedBatch>(&step))
            active_->boundary = std::move(*batch);
        else if (auto* recorded = std::get_if<DialogueToolRecorded>(&step))
            active_->boundary = std::move(*recorded);
        else if (auto* closing = std::get_if<DialogueCloseReady>(&step))
            active_->boundary = std::move(*closing);
        else if (auto* terminal = std::get_if<DialogueTurn>(&step))
            active_->boundary = std::move(*terminal);
        else if (auto* needed = std::get_if<DialogueNeedsCompact>(&step))
            active_->boundary = std::move(*needed);
    }
    Fault stopped_or_failed(DialogueStep step, Extent effect) {
        if (auto* closing = std::get_if<DialogueCloseReady>(&step)) {
            if (closing->cancelled)
                return {FaultKind::cancelled, effect, "interrupted at native boundary"};
            if (closing->failure) {
                auto value = failure(*closing->failure, effect);
                diagnose(*closing->failure);
                return value;
            }
            if (closing->cleanup) {
                auto value = failure(*closing->cleanup, effect);
                diagnose(*closing->cleanup);
                return value;
            }
        }
        if (auto* terminal = std::get_if<DialogueTurn>(&step)) {
            if (terminal->cancelled)
                return {FaultKind::cancelled, effect, "interrupted at native boundary"};
            if (terminal->failure) {
                auto value = failure(*terminal->failure, effect);
                diagnose(*terminal->failure);
                return value;
            }
            if (terminal->cleanup) {
                auto value = failure(*terminal->cleanup, effect);
                diagnose(*terminal->cleanup);
                return value;
            }
        }
        if (auto* error = std::get_if<DialogueFault>(&step)) {
            auto value = failure(*error, effect);
            diagnose(std::move(*error));
            return value;
        }
        return {FaultKind::unavailable, Extent::uncertain, "unexpected native dialogue receipt"};
    }
    template <class Op> void fail_step(DialogueStep step, Extent effect) {
        auto error = stopped_or_failed(step, effect);
        save_boundary(std::move(step));
        complete<Op>(std::move(error));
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
            auto mapped = failure(error, Extent::uncertain);
            diagnostic.emplace(CloseDiagnostic{mapped.kind, mapped.diagnostic});
            diagnose(std::move(error));
        }
        auto closed_memory = value.memory_closed || !value.history_opened;
        auto turn_id = active_ ? active_->lease.turn_id : std::string{};
        settle_sink(std::get<Request<CloseTurn>>(*pending_).input.kind,
                    closed_memory ? MemoryStatus::closed : MemoryStatus::unconfirmed, persisted,
                    diagnostic, std::move(value));
        if (closed_memory) {
            if (!turn_id.empty()) {
                stagnation_.clear(turn_id);
                if (tool_port_)
                    tool_port_->end_turn(turn_id);
            }
            active_.reset();
        }
        complete<CloseTurn>({std::move(memory), persisted, std::move(diagnostic)});
    }
    void continue_close() {
        if (!active_)
            return fault_pending({FaultKind::stale, Extent::uncertain, "no matching native turn"});
        if (std::holds_alternative<NoRecord>(active_->boundary)) {
            auto turn_id = active_->lease.turn_id;
            settle_sink(std::get<Request<CloseTurn>>(*pending_).input.kind, MemoryStatus::closed,
                        ClosePoint::not_attempted);
            stagnation_.clear(turn_id);
            if (tool_port_)
                tool_port_->end_turn(turn_id);
            active_.reset();
            return complete<CloseTurn>({MemoryClosed{}, ClosePoint::not_attempted, {}});
        }
        auto kind = intent(std::get<Request<CloseTurn>>(*pending_).input.kind);
        if (auto* closing = std::get_if<DialogueCloseReady>(&active_->boundary))
            return consume(owner_->close_turn(closing->ticket, kind));
        if (auto* terminal = std::get_if<DialogueTurn>(&active_->boundary))
            return closed(std::move(*terminal));
        if (auto* batch = std::get_if<DialogueAcceptedBatch>(&active_->boundary))
            return consume(owner_->abort_batch(batch->ticket));
        if (auto* recorded = std::get_if<DialogueToolRecorded>(&active_->boundary))
            return consume(owner_->abort_batch(recorded->ticket));
        if (auto* opened = std::get_if<DialogueOpened>(&active_->boundary)) {
            auto ticket = opened->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(std::move(*error), Extent::uncertain));
            return consume(owner_->preflight(ticket));
        }
        if (auto* needed = std::get_if<DialogueNeedsCompact>(&active_->boundary)) {
            auto ticket = needed->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(std::move(*error), Extent::uncertain));
            return consume(owner_->abandon_active_compact(ticket));
        }
        if (auto* prepared = std::get_if<DialoguePrepared>(&active_->boundary)) {
            auto ticket = prepared->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(std::move(*error), Extent::uncertain));
            return consume(owner_->submit(ticket)); // stopped before any provider submission
        }
        if (auto* draft = std::get_if<DialogueDraft>(&active_->boundary)) {
            auto ticket = draft->ticket;
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(std::move(*error), Extent::uncertain));
            return consume(owner_->accept(ticket)); // stopped before history publication
        }
        return fault_pending(
            {FaultKind::closure_pending, Extent::uncertain, "missing native record boundary"});
    }
    void deliver_sealed_reply(Ticket ticket) {
        if (!active_ || !pending_)
            return;
        auto* work = std::get_if<Request<Reply>>(&*pending_);
        if (!work || !same(work->ticket, ticket))
            return;
        auto* closing = std::get_if<DialogueCloseReady>(&active_->boundary);
        if (!closing || !active_->text)
            return fault_pending(
                {FaultKind::stale, Extent::not_applied, "no exact sealed native answer"});
        auto accepted = std::move(*active_->text);
        active_->text.reset();
        std::string body;
        body.reserve(accepted.source.bytes);
        for (auto const& part : accepted.source.response->message.parts)
            if (auto* text = std::get_if<ir::Text>(&part))
                body += text->text;
        if (body.size() != accepted.source.bytes)
            fault_pending(
                {FaultKind::schema, Extent::not_applied, "native accepted text extent changed"});
        else if (!closing->prompt_debug)
            complete<Reply>(sink_->enqueue({active_->binding, active_->message, std::move(body)}));
        else {
            auto delivered = sink_->enqueue({active_->binding, active_->message, body});
            if (std::holds_alternative<DeliveryRejected>(delivered))
                complete<Reply>(std::move(delivered));
            else
                start_reply_debug(closing->ticket, active_->lease.turn_id, std::move(body),
                                  std::move(delivered));
        }
    }
    void preflight_fence(DialogueTicket ticket, bool finalizing, bool manual) {
        active_->pending_input.reset();
        std::uint64_t reserve = 0;
        if (!manual && active_->round_index && active_->lease.kind == TurnKind::chat &&
            !active_->stop_latched && !finalizing) {
            RoundPreview probe;
            sink_->interject(active_->binding, active_->message,
                             lease::access::make_rw(static_cast<HumanInterjection&>(probe)));
            auto estimate = model::budget::token_count(probe.size, probe.size.chars != 0);
            if (probe.invalid || std::holds_alternative<ir::Error>(estimate))
                return fault_pending(
                    {FaultKind::schema, Extent::not_applied, "invalid pending input budget"});
            reserve = std::get<0>(estimate);
            if (reserve)
                active_->pending_input = probe.allowance;
        }
        consume(owner_->preflight(ticket, finalizing, manual, reserve));
    }
    std::optional<Fault> admit_fence_input(DialogueTicket ticket, InputAllowance allowance) {
        RoundInput input(lease::access::make_rw(*owner_), ticket,
                         active_->message + "-interject-" + std::to_string(active_->round_index) +
                             "-",
                         allowance);
        sink_->interject(active_->binding, active_->message,
                         lease::access::make_rw(static_cast<HumanInterjection&>(input)));
        for (auto& id : input.admissions)
            input_admitted(std::move(id));
        if (input.evidence)
            diagnose(*input.evidence);
        return std::move(input.refusal);
    }
    void complete_active_compact(DialogueActiveCompact value) {
        auto observed = extent(value.report.extent);
        const bool installed = value.report.installed;
        if (!value.report.cancelled || value.report.installed ||
            value.report.extent != model::Extent::not_submitted)
            sink_->compact_settled(active_->binding, active_->message, std::move(value.report));
        if (auto* opened = std::get_if<DialogueOpened>(&value.next)) {
            active_->boundary = *opened;
            if (!installed)
                return complete<Compact>(Compact::Result{CompactionUnchanged{}});
            return complete<Compact>(Compact::Result{CompactionInstalled{}});
        }
        auto terminal = std::visit([](auto item) -> DialogueStep { return std::move(item); },
                                   std::move(value.next));
        return fail_step<Compact>(std::move(terminal), observed);
    }
    void finish_compact_stage(Ticket ticket) {
        if (!pending_ || !compact_stage_receipt_)
            return;
        auto* work = std::get_if<Request<Compact>>(&*pending_);
        if (!work || !same(work->ticket, ticket))
            return;
        auto value = std::exchange(compact_stage_receipt_, {});
        complete_active_compact(std::move(*value));
    }
    void opening_result(Terminal<Open> result) {
        if (std::holds_alternative<Request<Open>>(*pending_))
            return complete<Open>(std::move(result));
        // A proved pre-open failure releases a background reservation without
        // CloseTurn. Discard only this attempt and its admitted tool scope.
        if (auto* error = std::get_if<Fault>(&result);
            error && error->extent == Extent::not_applied && active_) {
            end_event("failed");
            if (active_->tools_admitted)
                tool_port_->end_turn(active_->lease.turn_id);
            active_.reset();
        }
        complete<OpenBackground>(std::move(result));
    }
    void consume(DialogueStep step) {
        if (auto* wait = std::get_if<DialogueWait>(&step)) {
            if (wait->delta && active_ && pending_ &&
                std::holds_alternative<Request<Generate>>(*pending_)) {
                sink_->preview({active_->binding, active_->message, std::move(wait->delta->text)});
                wait->delta.reset();
            }
            return watch(std::move(*wait));
        }
        if (catalogue_done_)
            return control_result(std::move(step));
        if (!pending_)
            return io_fault(UV_EINVAL);
        if (std::holds_alternative<Request<Open>>(*pending_) ||
            std::holds_alternative<Request<OpenBackground>>(*pending_)) {
            if (auto* opened = std::get_if<DialogueOpened>(&step)) {
                if (!opened->point) {
                    auto ticket = opened->ticket;
                    active_->boundary = *opened;
                    return consume(owner_->checkpoint_opening(ticket));
                }
                auto result = point(std::move(*opened->point));
                active_->boundary = std::move(*opened);
                return opening_result(result);
            }
            if (std::holds_alternative<DialogueFault>(step)) {
                bool published = std::holds_alternative<DialogueOpened>(active_->boundary);
                bool unknown = std::get<DialogueFault>(step).code == DialogueCode::invariant;
                if (!published && !unknown)
                    active_->boundary = NoRecord{};
                auto error = stopped_or_failed(std::move(step), published ? Extent::applied
                                                                : unknown ? Extent::uncertain
                                                                          : Extent::not_applied);
                return opening_result(std::move(error));
            }
            auto applied = std::holds_alternative<DialogueCloseReady>(step) ||
                           (std::holds_alternative<DialogueTurn>(step) &&
                            std::get<DialogueTurn>(step).history_opened);
            auto error = stopped_or_failed(step, applied ? Extent::applied : Extent::not_applied);
            save_boundary(std::move(step));
            return opening_result(std::move(error));
        }
        if (std::holds_alternative<Request<Preflight>>(*pending_)) {
            if (auto* needed = std::get_if<DialogueNeedsCompact>(&step)) {
                auto budget = NeedsCompaction{needed->target, needed->reserved};
                active_->boundary = *needed;
                return complete<Preflight>(Preflight::Result{budget});
            }
            if (auto* prepared = std::get_if<DialoguePrepared>(&step)) {
                active_->boundary = *prepared;
                if (auto allowance = std::exchange(active_->pending_input, {});
                    allowance && !active_->stop_latched) {
                    if (auto error = admit_fence_input(prepared->ticket, *allowance))
                        return fault_pending(std::move(*error));
                    return consume(owner_->preflight(prepared->ticket));
                }
                return complete<Preflight>(Preflight::Result{Prepared{}});
            }
            return fail_step<Preflight>(std::move(step), Extent::not_applied);
        }
        if (std::holds_alternative<Request<Compact>>(*pending_)) {
            if (auto* compacted = std::get_if<DialogueActiveCompact>(&step)) {
                if (compacted->report.proposal) {
                    auto proposal = std::move(*compacted->report.proposal);
                    compacted->report.proposal.reset();
                    auto ticket = std::get<Request<Compact>>(*pending_).ticket;
                    compact_stage_receipt_.emplace(std::move(*compacted));
                    auto admitted = sink_->stage_compact_proposal(
                        active_->binding, active_->message, std::move(proposal),
                        [this, ticket] { finish_compact_stage(ticket); });
                    if (admitted == Enqueue::queued)
                        return;
                    return finish_compact_stage(ticket);
                }
                return complete_active_compact(std::move(*compacted));
            }
            // Pre-submission refusal may arrive before a compact run exists.
            // Settle that request now, so idle dispatch cannot resubmit it.
            if (sink_->compact_pending(active_->binding, active_->message)) {
                DialogueCompactReport report;
                if (auto* fault = std::get_if<DialogueFault>(&step))
                    report.failure = *fault;
                if (auto* close = std::get_if<DialogueCloseReady>(&step);
                    close && !close->cancelled)
                    report.failure = close->failure;
                if (auto* turn = std::get_if<DialogueTurn>(&step); turn && !turn->cancelled)
                    report.failure = turn->failure;
                if (report.failure)
                    sink_->compact_settled(active_->binding, active_->message, std::move(report));
            }
            return fail_step<Compact>(std::move(step), Extent::not_applied);
        }
        if (std::holds_alternative<Request<Generate>>(*pending_)) {
            if (auto* draft = std::get_if<DialogueDraft>(&step)) {
                active_->boundary = *draft;
                return complete<Generate>(Generate::Result{DraftRef{draft->ticket.sequence}});
            }
            auto observed = std::holds_alternative<DialogueCloseReady>(step)
                                ? extent(std::get<DialogueCloseReady>(step).extent)
                            : std::holds_alternative<DialogueTurn>(step)
                                ? extent(std::get<DialogueTurn>(step).extent)
                                : Extent::uncertain;
            return fail_step<Generate>(std::move(step), observed);
        }
        if (std::holds_alternative<Request<Accept>>(*pending_)) {
            if (auto* batch = std::get_if<DialogueAcceptedBatch>(&step);
                batch && batch->accepted && !batch->calls.empty()) {
                std::vector<CallId> ordered;
                ordered.reserve(batch->calls.size());
                for (auto const& item : batch->calls)
                    ordered.push_back({item.call_id});
                std::optional<MidTextRef> mid;
                std::variant<std::monostate, MidTextRef> mid_variant{std::monostate{}};
                // Background observations deliver a final task notice without a human preview route.
                if (auto text = answer(batch->accepted);
                    active_->lease.kind == TurnKind::chat && text && text->bytes > 0) {
                    mid.emplace(MidTextRef{batch->batch, std::move(*text)});
                    mid_variant = *mid;
                }
                auto batch_id = batch->batch;
                active_->batch.emplace(
                    ActiveBatch{batch_id, batch->accepted, batch->calls, std::move(mid), 0});
                active_->boundary = std::move(*batch);
                return complete<Accept>(Accept::Result{
                    Batch{BatchRef{batch_id}, std::move(ordered), std::move(mid_variant)}});
            }
            if (auto* accepted = std::get_if<DialogueCloseReady>(&step);
                accepted && accepted->accepted) {
                auto text = answer(accepted->accepted);
                if (!text)
                    return fail_step<Accept>(std::move(step), Extent::applied);
                TextRef reference{accepted->ticket.sequence, std::move(*text)};
                active_->text = reference;
                active_->boundary = std::move(*accepted);
                return complete<Accept>(Accept::Result{Answer{std::move(reference)}});
            }
            return fail_step<Accept>(std::move(step), Extent::not_applied);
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
                active_->boundary = std::move(*sealed);
                return complete<SealRound>(result);
            }
            return fail_step<SealRound>(std::move(step), Extent::uncertain);
        }
        if (std::holds_alternative<Request<CloseTurn>>(*pending_)) {
            if (auto* terminal = std::get_if<DialogueTurn>(&step))
                return closed(std::move(*terminal));
            if (auto* closing = std::get_if<DialogueCloseReady>(&step)) {
                active_->boundary = std::move(*closing);
                return continue_close();
            }
            return fault_pending(stopped_or_failed(std::move(step), Extent::uncertain));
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
            identity_wait_ = *wait;
            return watch_fd(wait->fd);
        }
        auto ticket = needed->ticket;
        if (auto_cancelled_) {
            if (auto error = owner_->stop(ticket))
                return fault_pending(failure(*error, Extent::not_applied));
            return consume(owner_->abandon_active_compact(ticket));
        }
        if (auto* error = std::get_if<DialogueFault>(&value))
            return consume(owner_->refuse_active_compact(ticket, std::move(*error)));
        auto now = dialogue_timestamp();
        persistence::Hash random{};
        if (!now || RAND_bytes(random.data(), static_cast<int>(random.size())) != 1)
            return consume(
                owner_->refuse_active_compact(ticket, DialogueFault{DialogueCode::invalid}));
        auto [tools, choice] = compact_tools();
        consume(owner_->compact_active(
            ticket, {"auto-compact:" + persistence::hex(random),
                     std::move(*now),
                     recipe_->archive_timezone,
                     recipe_->policy.generation,
                     recipe_->policy.request,
                     recipe_->limits,
                     recipe_->compact_timeout_ms,
                     std::get<std::vector<prompt::EpochContribution>>(std::move(value)),
                     recipe_->memory_proposals,
                     {},
                     std::move(tools),
                     std::move(choice)}));
    }
    void begin(Request<Open>& request) {
        auto user = std::move(request.input.opening);
        auto lease = request.ticket.owner;
        active_.emplace(Active{lease, user.binding, user.message_id, NoRecord{}});
        if (bool(user.text) == bool(user.human_body) || user.body || user.binding.empty() ||
            request.ticket.owner.kind != TurnKind::chat || lease.turn_id != user.message_id) {
            return complete<Open>(
                Fault{FaultKind::schema, Extent::not_applied, "invalid native human opening"});
        }
        if (user.human_body) {
            auto body = history::human_body_code(*user.human_body);
            if (body != history::HumanBodyCode::ok) {
                const bool unsupported = body == history::HumanBodyCode::requires_artifact_exposure;
                auto diagnostic = unsupported ? "Native human body requires artifact exposure."
                                              : "Invalid native human semantic body.";
                sink_->diagnose({DialogueCode::invalid,
                                 unsupported ? FaultKind::unsupported : FaultKind::schema,
                                 diagnostic});
                return complete<Open>(
                    Fault{unsupported ? FaultKind::unsupported : FaultKind::schema,
                          Extent::not_applied, diagnostic});
            }
        }
        begin_text(user.text ? std::move(*user.text) : std::string{}, std::move(user.human_body),
                   {});
    }
    void begin_observation(BackgroundInput input, Lease lease) {
        if (!input.reference || input.turn_id != lease.turn_id ||
            lease.kind != TurnKind::background)
            return opening_result(Fault{FaultKind::schema, Extent::not_applied,
                                        "invalid native observation identity"});
        auto opening = sink_->take_observation(std::move(input));
        if (!opening)
            return opening_result(
                Fault{FaultKind::stale, Extent::not_applied, "unavailable native observation"});
        if (opening->binding.empty() || opening->route.scope.empty() || opening->text.empty() ||
            !ir::valid_utf8(opening->text))
            return opening_result(
                Fault{FaultKind::schema, Extent::not_applied, "invalid native observation"});
        active_.emplace(Active{lease, std::move(opening->binding), lease.turn_id, NoRecord{}});
        auto text = std::move(opening->text);
        begin_text(std::move(text), {}, std::move(opening));
    }
    void begin_text(std::string text, std::optional<history::HumanBody> human_body,
                    std::optional<ObservationOpening> observation) {
        auto lease = active_->lease;
        if (!recipe_) {
            auto diagnostic = selection_absent_ ? "No active model. Select one with /model."
                                                : "Native selected model recipe unavailable.";
            sink_->diagnose(
                {DialogueCode::settings_unobserved, FaultKind::unavailable, diagnostic});
            return opening_result(Fault{FaultKind::unavailable, Extent::not_applied, diagnostic});
        }
        auto now = dialogue_timestamp();
        if (!now)
            return opening_result(Fault{FaultKind::unavailable, Extent::not_applied,
                                        "opening timestamp unavailable"});
        auto epoch = owner_->epoch();
        if (auto* error = std::get_if<DialogueFault>(&epoch)) {
            diagnose(*error);
            return opening_result(failure(*error, Extent::not_applied));
        }
        auto observed = std::get<prompt::EpochObservation>(std::move(epoch));
        auto policy = recipe_->policy;
        policy.timestamp = *now;
        auto surface = recipe_->surface;
        auto frozen_tools = recipe_->frozen_tools;
        bool tools_enabled = recipe_->tools_enabled;
        if (tool_port_ && tool_port_->tools_enabled()) {
            tools_enabled = true;
            frozen_tools = tool_port_->frozen_tools();
            surface.policy.tool_choice = tool_port_->tool_choice();
        }
        auto opening = observation
                           ? OpeningContext{std::move(observation->route),
                                            {},
                                            std::move(observation->destinations)}
                           : sink_->take_opening_context(active_->binding, active_->message);
        active_->opening_route = opening.route;
        turn_event_ = route_event(lease.turn_id, opening.route.value_or(channel::UserRoute{}));
        turn_event_["round"] = 0;
        turn_event_["tool_count"] = 0;
        events_.fire("turn.start", turn_event_, events_.observed() ? observed_model() : nullptr);
        if (tool_port_ && !tool_port_->begin_turn(lease.turn_id, std::move(opening.route),
                                                  std::move(opening.destinations)))
            return opening_result(Fault{FaultKind::unavailable, Extent::not_applied,
                                        "native tool turn admission failed"});
        active_->tools_admitted = bool(tool_port_);
        auto contributions = observed.cold() ? recipe_->cold : recipe_->warm;
        if (observed.cold() && recipe_->persisted_identity && tools_enabled)
            contributions = prompt::with_tool_authors(std::move(contributions), tool_guidance());
        active_->boundary = std::monostate{};
        auto turn = lease.turn_id;
        auto response = turn + "-assistant";
        consume(owner_->begin({std::move(turn),
                               active_->message,
                               std::move(text),
                               std::move(*now),
                               std::move(response),
                               observation ? "resident-observation" : "resident-human-text",
                               std::move(observed),
                               std::move(contributions),
                               prompt::RuntimePlacement::history,
                               std::move(policy),
                               std::move(surface),
                               recipe_->limits,
                               recipe_->timeout_ms,
                               recipe_->stream,
                               false,
                               bool(auto_profile_),
                               std::move(human_body),
                               std::move(frozen_tools),
                               tools_enabled,
                               std::move(opening.handoffs),
                               observation ? DialogueSource::observation : DialogueSource::human,
                               observation ? std::move(observation->capture) : std::nullopt}));
    }
    void submit_tool(Ticket ticket, std::size_t part_index, CallPosition position,
                     std::optional<ToolTransformResult> resumed = {}) {
        auto const& call =
            std::get<ir::ToolCall>(active_->batch->response->message.parts[part_index]);
        active_->invoking_tool = true;
        const bool resumed_once = resumed.has_value();
        if (!resumed_once) {
            active_->tool_started_ns = uv_hrtime();
            auto component = call.name;
            if (component == "call_tool") {
                for (auto key : {"alias", "name"}) {
                    if (!call.arguments.contains(key) || !call.arguments[key].is_string() ||
                        call.arguments[key] == "")
                        continue;
                    component = call.arguments[key].get<std::string>();
                    break;
                }
            }
            tool_event_ = {{"turn_id", active_->lease.turn_id},
                           {"call_id", call.call_id},
                           {"tool_name", call.name},
                           {"subsystem", "execution"},
                           {"component", std::move(component)}};
            turn_event_["tool_count"] = ++active_->observed_calls;
            tool_event_["tool_count"] = active_->observed_calls;
            tool_event_["round"] = active_->round_index + 1;
            active_->show_activity = active_->lease.kind == TurnKind::chat &&
                                     sink_->tool_activity(active_->binding, active_->message);
            if (active_->show_activity) {
                channel::ToolEcho started{channel::EchoCode::ready};
                started.round = active_->round_index + 1;
                started.tool_name = tool_event_["component"].get<std::string>();
                started.activity = execution::activity_start(call, active_->observed_calls);
                sink_->tool_echo(active_->binding, active_->message, std::move(started));
            }
            events_.fire("turn.tool_call_before", tool_event_,
                         events_.observed() && position.index == 0 ? observed_model() : nullptr);
        }
        ToolCallRequest request{
            active_->lease.turn_id, call.call_id, call.name, call.arguments,
            active_->round_index,   position,     true,      std::move(resumed)};
        // A hint from the accepted batch only. Invoke and delivery remain scalar.
        auto width = resumed_once ? 1 : tool_port_->source_width(call.name);
        for (auto i = position.index + 1; i < position.count && i - position.index < width; ++i) {
            auto const& next = active_->batch->calls[i];
            auto const& parts = active_->batch->response->message.parts;
            if (next.part_index >= parts.size())
                break;
            auto candidate = std::get_if<ir::ToolCall>(&parts[next.part_index]);
            if (!candidate || candidate->name != call.name || candidate->call_id != next.call_id ||
                !candidate->arguments.is_object() || ir::validate_wire_json(candidate->arguments) ||
                !ir::valid_utf8(candidate->call_id))
                break;
            request.following.push_back(candidate->arguments);
        }
        auto admitted = tool_port_->submit_call(
            std::move(request), [this, ticket, call_id = call.call_id, tool_name = call.name,
                                 part_index, resumed_once](ToolCallOutcome outcome) mutable {
                if (resumed_once && std::holds_alternative<ToolTransform>(outcome))
                    outcome =
                        Fault{FaultKind::schema, Extent::uncertain, "repeated tool transformation"};
                finish_invoke(ticket, std::move(call_id), std::move(tool_name), part_index,
                              std::move(outcome));
            });
        if (admitted != Enqueue::queued) {
            active_->invoking_tool = false;
            fault_pending({FaultKind::unavailable, Extent::not_applied,
                           "native tool execution port rejected call"});
        }
    }
    void resume_transform(Ticket ticket, std::size_t index, DialogueSideReceipt receipt) {
        auto* work = active_ && pending_ ? std::get_if<Request<Invoke>>(&*pending_) : nullptr;
        if (!work || !same(work->ticket, ticket))
            return;
        active_->invoking_tool = false;
        if (auto* error = std::get_if<Fault>(&receipt))
            return fault_pending(std::move(*error));
        ToolTransformResult answer{false, "isolated generation unavailable, not submitted"};
        if (auto* step = std::get_if<DialogueStep>(&receipt)) {
            if (auto* error = std::get_if<DialogueFault>(step))
                diagnose(*error);
            if (auto* done = std::get_if<DialogueTurn>(step)) {
                if (done->cleanup) {
                    diagnose(*done->cleanup);
                    return fault_pending(failure(*done->cleanup, Extent::uncertain));
                }
                if (done->failure)
                    diagnose(*done->failure);
                if (done->cancelled)
                    return fault_pending(
                        {FaultKind::unavailable, Extent::uncertain, "tool transform cancelled"});
                if (done->response && done->joined && !done->failure) {
                    answer = {true, {}};
                    for (auto const& part : done->response->message.parts)
                        if (auto* segment = std::get_if<ir::Text>(&part))
                            answer.text += segment->text;
                } else if (done->extent == model::Extent::submitted)
                    answer.text =
                        "isolated generation failed after submission, do not automatically retry";
                else if (done->extent != model::Extent::not_submitted)
                    answer.text =
                        "isolated generation failed with unknown submission, do not automatically retry";
            }
        }
        submit_tool(ticket, index, work->input.position, std::move(answer));
    }
    void finish_invoke(Ticket ticket, std::string call_id, std::string tool_name,
                       std::size_t part_index, ToolCallOutcome outcome) {
        if (!on_owner())
            return;
        auto* work = active_ && pending_ ? std::get_if<Request<Invoke>>(&*pending_) : nullptr;
        if (!work || !same(work->ticket, ticket)) {
            auto* late = std::get_if<ToolCallResult>(&outcome);
            if (late)
                late->settle(ToolFacetDeliveryAction::abort, [](bool ok) {
                    if (!ok)
                        std::fputs("retired tool delivery abort failed\n", stderr);
                });
            return;
        }
        active_->invoking_tool = false;
        if (auto* error = std::get_if<Fault>(&outcome))
            return fault_pending(std::move(*error));
        auto batch_ticket = [&]() -> std::optional<DialogueTicket> {
            if (auto* batch = std::get_if<DialogueAcceptedBatch>(&active_->boundary))
                return batch->ticket;
            if (auto* recorded = std::get_if<DialogueToolRecorded>(&active_->boundary))
                return recorded->ticket;
            return {};
        }();
        if (auto* transform = std::get_if<ToolTransform>(&outcome)) {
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
                                   resume_transform(ticket, part_index, std::move(receipt));
                               },
                               {},
                               true});
            return consume_side(
                owner_->transform(*batch_ticket, std::move(call_id), std::move(*transform)));
        }
        auto result = std::get<ToolCallResult>(std::move(outcome));
        auto abort_unpublished = [&](Fault failure) {
            active_->invoking_tool = true;
            result.settle(
                ToolFacetDeliveryAction::abort,
                [port = delivery_callback_, failure = std::move(failure)](bool aborted) mutable {
                    port->owner->active_->invoking_tool = false;
                    if (!aborted)
                        failure.diagnostic += "; tool delivery abort failed";
                    port->owner->fault_pending(std::move(failure));
                });
        };
        if (!batch_ticket || !active_->batch)
            return abort_unpublished(
                {FaultKind::stale, Extent::applied, "missing active native tool batch"});
        auto now = dialogue_timestamp();
        if (!now)
            return abort_unpublished({FaultKind::unavailable, Extent::applied,
                                      "native timestamp unavailable for tool result"});
        auto const& value = result.result.value;
        if (!ir::valid_utf8(value.content) ||
            (value.structured && ir::validate_wire_json(*value.structured)))
            return abort_unpublished(
                {FaultKind::schema, Extent::applied, "invalid native tool result encoding"});
        const bool tool_ok = result.result.value.ok;
        tool_done(tool_ok);
        const bool complete_result = tool_ok && value.snapshot_refs.empty();
        const bool stop_after_batch = result.stop_after_batch;
        active_->last_tool_name = tool_name;
        active_->last_tool_summary =
            result.result.value.content.size() > 200
                ? result.result.value.content.substr(
                      0, utf8::prefix_end(result.result.value.content, 200))
                : result.result.value.content;
        std::string structured =
            result.stagnation_structured_json ? std::move(*result.stagnation_structured_json)
            : result.result.structured_json   ? *result.result.structured_json
            : result.result.value.structured  ? result.result.value.structured->dump()
                                              : std::string("{}");
        std::string text = result.stagnation_text ? std::move(*result.stagnation_text)
                                                  : result.result.value.content;
        auto verdict = stagnation_.observe_accepted(
            {active_->lease.turn_id, active_->batch->response, part_index, call_id,
             result.provider_id,
             turn_guard::ResultFields{tool_ok, {std::move(structured)}, std::move(text)}});
        const bool stagnated = verdict.code == turn_guard::DigestCode::ok &&
                               verdict.verdict.kind != turn_guard::Kind::ok;
        auto advice = (result.finalization_required || stagnated) ? ToolLoopAdvice::finalize
                                                                  : ToolLoopAdvice::continue_loop;
        // The admitted Invoke owns the completion through commit and final ACK.
        // Publishing the context can fail independently after a successful commit.
        bool whole = result.publishes_full_result() && active_->opening_route &&
                     !active_->opening_route->scope.empty();
        bool delivery = whole || result.commit_delivery || result.abort_delivery ||
                        result.acknowledge || result.physical_delivery;
        auto error = owner_->publish_tool_result(
            *batch_ticket, call_id, std::move(result.result), std::move(*now), delivery,
            std::move(result.success_hint), std::move(result.contexts));
        active_->invoking_tool = true;
        delivering_.emplace(std::move(result));
        bool refused = bool(error);
        auto accepted = [port = delivery_callback_, point = *batch_ticket,
                         call_id = std::move(call_id), tool_ok, stop_after_batch, advice, whole,
                         complete_result, error = std::move(error)](bool committed) mutable {
            auto step = error ? DialogueStep{std::move(*error)}
                              : port->owner->owner_->finish_tool_result(point, committed);
            if (committed)
                port->owner->events_.fire("turn.tool_result_committed",
                                          {{"turn_id", port->owner->active_->lease.turn_id},
                                           {"call_id", call_id},
                                           {"complete", complete_result}});
            if (committed && whole)
                port->owner->delivering_->full_publication(
                    port->owner->active_->opening_route->scope);
            auto result = std::move(*port->owner->delivering_);
            port->owner->delivering_.reset();
            result.settle(
                committed ? ToolFacetDeliveryAction::acknowledge : ToolFacetDeliveryAction::abort,
                [port, step = std::move(step), published = committed, call_id = std::move(call_id),
                 tool_ok, stop_after_batch, advice, echo_tag = std::move(result.echo_tag),
                 echo_alias = std::move(result.echo_alias)](bool settled) mutable {
                    port->owner->active_->invoking_tool = false;
                    const char* detail =
                        published ? "tool delivery acknowledgement failed after publication"
                                  : "tool delivery abort failed";
                    if (auto* recorded = std::get_if<DialogueToolRecorded>(&step)) {
                        // This exact receipt has survived L1 commit, context publication and
                        // delivery acknowledgement. Neither retries nor replay invoke this edge.
                        if (settled && port->owner->active_->lease.kind == TurnKind::chat) {
                            auto& active = *port->owner->active_;
                            auto echo = port->owner->owner_->tool_echo(
                                *recorded, call_id, echo_tag, active.round_index + 1,
                                active.show_activity ? active.observed_calls : 0, echo_alias);
                            if (!echo_alias.empty())
                                echo.tool_name = std::move(echo_alias);
                            echo.elapsed_ms = (uv_hrtime() - active.tool_started_ns) / 1000000;
                            port->owner->sink_->tool_echo(active.binding, active.message,
                                                          std::move(echo));
                        }
                        port->owner->active_->boundary = std::move(*recorded);
                        ++port->owner->active_->batch->recorded;
                        if (!settled)
                            return port->owner->fault_pending(
                                {FaultKind::transport, Extent::applied, detail});
                        return port->owner->complete<Invoke>(RecordedResult{
                            CallId{std::move(call_id)}, tool_ok, stop_after_batch, advice});
                    }
                    auto error = port->owner->stopped_or_failed(step, Extent::applied);
                    if (!settled) {
                        error.diagnostic += "; ";
                        error.diagnostic += detail;
                    }
                    port->owner->save_boundary(std::move(step));
                    port->owner->complete<Invoke>(std::move(error));
                });
        };
        if (refused)
            return accepted(false);
        delivering_->settle(ToolFacetDeliveryAction::commit, std::move(accepted));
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
        auto_profile_ = std::move(port);
        return true;
    }
    prompt::ToolGuidance tool_guidance() const {
        return tool_port_ ? tool_port_->guidance() : prompt::ToolGuidance{};
    }
    void fire_core_event(std::string topic, ir::Json event) {
        events_.fire(std::move(topic), std::move(event));
    }
    std::uint64_t subscribe_core_events(ObservationPort sink) {
        events_.seed_model(observed_model());
        return events_.subscribe(std::move(sink));
    }
    void unsubscribe_core_events(std::uint64_t id) {
        events_.unsubscribe(id);
    }
    bool bind_failure_observer(TurnFailureObserver observer) {
        if (!on_owner() || failure_observer_ || !observer || active_ || pending_)
            return false;
        failure_observer_ = std::move(observer);
        return true;
    }
    bool bind_tool_port(std::unique_ptr<ToolExecutionPort> port) {
        if (!on_owner() || tool_port_ || !port || active_ || pending_)
            return false;
        tool_port_ = std::move(port);
        if (recipe_) {
            if (auto tools = tool_port_->frozen_tools()) {
                recipe_->frozen_tools = std::move(tools);
                recipe_->tools_enabled = true;
                recipe_->surface.policy.tool_choice = "auto";
            }
        }
        return true;
    }
    bool supports_compaction() const noexcept {
        return bool(auto_profile_);
    }
    bool attach(uv_loop_t& loop, std::unique_ptr<DialogueOwner> owner, std::uint64_t generation,
                std::optional<DialogueTextRecipe> recipe,
                std::unique_ptr<DialogueTextSink> sink) noexcept {
        auto valid_recipe = [&]() {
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
        owner_thread_ = std::this_thread::get_id();
        poisoned_ = false;
        last_sequence_ = 0;
        loop_ = &loop;
        owner_ = std::move(owner);
        sink_ = std::move(sink);
        catalogue_generation_ = generation;
        selection_absent_ = !recipe;
        recipe_ = std::move(recipe);
        return true;
    }
    struct RefreshReceiver {
        using value_type = RefreshSourceAwaitable::async_result_type;
        Impl* owner;
        void emplace(value_type&& result) noexcept {
            if (result.has_value())
                owner->control_result(RefreshSourceObserved{std::move(result.value())});
            else
                owner->control_result(Fault{FaultKind::transport, Extent::not_applied,
                                            "native catalogue source read: " +
                                                std::to_string(result.error().system)});
        }
    };
    void start_refresh(RefreshSourceReadRequest value) {
        static constexpr auto blueprint =
            flux_foundry::make_blueprint<RefreshReadJob, RefreshFlowError>() |
            ff_static::await_inline<RefreshSourceAwaitable>() | flux_foundry::end();
        RefreshReceiver receiver{this};
        auto runner = flux_foundry::make_runner_view(blueprint, receiver);
        if (!runner(RefreshReadJob{loop_, std::move(value.source)}))
            receiver.emplace(flux_foundry::error_t<RefreshFlowError>{RefreshFlowError{UV_ENOMEM}});
    }
    struct ReplyDebugReceiver {
        using value_type = ReplyDebugAwaitable::async_result_type;
        Impl* owner;
        DialogueTicket ticket;
        void emplace(value_type&& result) noexcept {
            if (!result.has_value())
                std::fputs("native private reply diagnostic worker refused\n", stderr);
            auto code = result.has_value() ? result.value() : model::PromptDebugCode::write_failed;
            if (!owner->owner_->observe_reply_debug(ticket, code))
                std::fputs("native reply diagnostic receipt is stale\n", stderr);
            // Preserve the original acceptance, even if the optional log failed.
            auto accepted = std::exchange(owner->debug_reply_, {});
            if (!accepted)
                std::terminate(); // exactly one physical completion
            owner->complete<Reply>(std::move(*accepted));
        }
    };
    void start_reply_debug(DialogueTicket ticket, std::string turn, std::string body,
                           Reply::Result accepted) {
        static constexpr auto blueprint =
            flux_foundry::make_blueprint<ReplyDebugJob, RefreshFlowError>() |
            ff_static::await_inline<ReplyDebugAwaitable>() | flux_foundry::end();
        auto acceptance = std::holds_alternative<OutboxAccepted>(accepted)
                              ? model::human_debug::ReplyAcceptance::outbox
                              : model::human_debug::ReplyAcceptance::stream;
        debug_reply_.emplace(std::move(accepted));
        ReplyDebugReceiver receiver{this, ticket};
        auto runner = flux_foundry::make_runner_view(blueprint, receiver);
        if (!runner(ReplyDebugJob{loop_, std::move(turn), std::move(body), acceptance}))
            receiver.emplace(flux_foundry::error_t<RefreshFlowError>{RefreshFlowError{UV_ENOMEM}});
    }
    std::pair<ir::ToolBatch, std::string> compact_tools() const {
        if (tool_port_ && tool_port_->tools_enabled()) {
            auto tools = tool_port_->frozen_tools();
            if (tools && !ir::tool_definitions(tools).empty())
                return {std::move(tools), tool_port_->tool_choice()};
        }
        if (recipe_ && recipe_->tools_enabled && recipe_->frozen_tools &&
            !ir::tool_definitions(recipe_->frozen_tools).empty())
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
                        auto [tools, choice] = compact_tools();
                        confirm->handoff->frozen_tools = std::move(tools);
                        confirm->handoff->tool_choice = std::move(choice);
                    }
                    consume(std::visit(
                        [this](auto request) { return owner_->control(std::move(request)); },
                        std::move(value)));
                } else if constexpr (std::is_same_v<T, DialogueCompactInput>) {
                    if (!value.frozen_tools) {
                        auto [tools, choice] = compact_tools();
                        value.frozen_tools = std::move(tools);
                        value.tool_choice = std::move(choice);
                    }
                    consume(owner_->compact(std::move(value)));
                } else if constexpr (std::is_same_v<T, model::PaidHeartbeat>)
                    consume(owner_->paid_heartbeat(std::move(value)));
                else if constexpr (std::is_same_v<T, IdentityPromptRead>)
                    control_result(value);
                else if constexpr (std::is_same_v<T, IdentityPromptWait>) {
                    identity_wait_ = value;
                    watch_fd(value.fd);
                } else if constexpr (std::is_same_v<T, ResetOfferRequest>) {
                    if (value.fresh)
                        if (auto refusal = owner_->cancel_reset_offer())
                            return control_result(ResetOfferObserved{std::move(*refusal)});
                    control_result(ResetOfferObserved{owner_->offer_reset(value.clear_personal)});
                } else if constexpr (std::is_same_v<T, ResetDiscardRequest>)
                    control_result(ResetDiscarded{owner_->cancel_reset_offer()});
                else if constexpr (std::is_same_v<T, RefreshSourceReadRequest>)
                    start_refresh(std::move(value));
                else {
                    auto step = owner_->reset(std::move(value));
                    if (auto* refused = std::get_if<DialogueFault>(&step))
                        control_result(ResetAdmissionRefused{std::move(*refused)});
                    else
                        consume(std::move(step));
                }
            },
            std::move(input));
    }
    Enqueue catalogue(ResidentControlWork input, CatalogueControlDone done) noexcept {
        if (!on_owner() || poisoned_ || catalogue_join_)
            return Enqueue::closed;
        if (active_ || pending_ || waiting_ || identity_wait_ || catalogue_done_ || side_ ||
            paid_cancel_)
            return Enqueue::full;
        if (!done ||
            !std::visit(
                [this](auto const& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, CatalogueControlInput>)
                        return std::visit(
                            [this](auto const& request) {
                                if constexpr (requires { request.generation; })
                                    return request.generation == catalogue_generation_;
                                else if constexpr (std::is_same_v<std::decay_t<decltype(request)>,
                                                                  DialogueCatalogueRefreshRequest>)
                                    return request.candidate.expected_generation ==
                                           catalogue_generation_;
                                else
                                    return true; // domain checks exact advice
                            },
                            value);
                    else if constexpr (std::is_same_v<T, DialogueCompactInput>)
                        return value.generation == catalogue_generation_;
                    else if constexpr (std::is_same_v<T, model::PaidHeartbeat>)
                        return value.key.anchor.catalogue == catalogue_generation_;
                    else
                        return std::is_same_v<T, IdentityPromptRead> ||
                               std::is_same_v<T, ResetOfferRequest> ||
                               std::is_same_v<T, ResetDiscardRequest> ||
                               std::is_same_v<
                                   T, RefreshSourceReadRequest>; // other actions are continuations
                },
                input))
            return Enqueue::invalid;
        // The reservation persists through every continuation. A shutdown
        // waits for the whole admitted transaction, not the first receipt.
        catalogue_done_ = std::move(done);
        run_control(std::move(input));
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
        auto opened = owner_->begin_paid_cancel(std::move(value));
        if (!opened.status)
            return opened.status.code == model::PollCode::busy ? Enqueue::full : Enqueue::invalid;
        paid_cancel_.emplace(PaidCancelWatch{opened.ticket, opened.fd, std::move(done)});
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
        return owner_->cancel_hot_compact(std::move(permit));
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
            value->history_timezone = recipe_->archive_timezone;
        if (auto* value = std::get_if<DialogueStatus>(&result);
            value && (poisoned_ || unresolved_control_ || (!recipe_ && !selection_absent_)))
            value->activity = "faulted";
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
            auto opened = owner_->begin_tool_capture(std::move(query));
            if (!opened.status)
                return opened.status.code == model::PollCode::busy ? Enqueue::full
                                                                   : Enqueue::invalid;
            tool_capture_.emplace(ToolCaptureWatch{opened.ticket, opened.fd, std::move(done)});
            watch_fd(opened.fd);
            return Enqueue::queued;
        }
        if (active_ || pending_ || waiting_ || identity_wait_ || catalogue_done_ || side_ ||
            paid_cancel_)
            return Enqueue::full;
        // Use the control watch and shutdown reservation. Release it before the
        // client starts measurement from the capture callback.
        catalogue_done_ =
            [done = std::move(done)](CatalogueControlResult value,
                                     DialogueEpochResult) mutable -> CatalogueControlProgress {
            TextCaptureResult result = DialogueFault{DialogueCode::invariant};
            if (auto* fault = std::get_if<Fault>(&value))
                result = std::move(*fault);
            else if (auto* step = std::get_if<DialogueStep>(&value)) {
                if (auto* error = std::get_if<DialogueFault>(step))
                    result = std::move(*error);
                else if (auto* receipt = std::get_if<DialogueControlReceipt>(step)) {
                    if (auto* captured =
                            std::get_if<model::HostTextEndpointReceipt>(&receipt->value))
                        result = std::move(*captured);
                }
            }
            return DialogueControlPublication{KeepDialogueRecipe{},
                                              {},
                                              [done = std::move(done), result = std::move(result)](
                                                  std::optional<DialogueCode> error) mutable {
                                                  if (error)
                                                      return done(DialogueFault{*error});
                                                  done(std::move(result));
                                              }};
        };
        consume(owner_->capture_text_endpoint(std::move(query)));
        return Enqueue::queued;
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
            [operation, done = std::move(done)](DialogueSideReceipt receipt) {
                if (auto* fault = std::get_if<Fault>(&receipt))
                    return done(std::move(*fault));
                if (auto* step = std::get_if<DialogueStep>(&receipt)) {
                    if (auto* error = std::get_if<DialogueFault>(step))
                        return done(TextFailure{model::Extent::not_submitted, diagnostic(*error)});
                    if (auto* turn = std::get_if<DialogueTurn>(step))
                        return done(detach_text(operation, std::move(*turn)));
                }
                done(TextFailure{model::Extent::unknown,
                                 diagnostic(DialogueFault{DialogueCode::invariant})});
            },
            {},
            true});
        consume_side(owner_->isolated_text(std::move(input), operation));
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
        if (auto* error = std::get_if<DialogueFault>(&epoch)) {
            done(DialogueStep{std::move(*error)});
            return Enqueue::queued;
        }
        auto observed = std::get<prompt::EpochObservation>(std::move(epoch));
        auto policy = recipe_->policy;
        policy.timestamp = *now;
        auto contributions = observed.cold() ? recipe_->cold : recipe_->warm;
        side_event_ = route_event(input.message, input.side_route.value_or(channel::UserRoute{}));
        side_event_["turn_kind"] = "btw";
        events_.fire("turn.start", side_event_);
        side_.emplace(Side{std::move(input.binding), input.message, std::move(done)});
        auto turn = input.message;
        auto response = turn + "-assistant";
        auto surface = recipe_->surface;
        auto tools = recipe_->frozen_tools;
        if (tool_port_ && tool_port_->tools_enabled()) {
            tools = tool_port_->frozen_tools();
            surface.policy.tool_choice = tool_port_->tool_choice();
        }
        bool enabled = bool(tools);
        if (observed.cold() && recipe_->persisted_identity && enabled)
            contributions = prompt::with_tool_authors(std::move(contributions), tool_guidance());
        consume_side(owner_->begin({std::move(turn),
                                    std::move(input.message),
                                    std::move(input.text),
                                    std::move(*now),
                                    std::move(response),
                                    "resident-human-side",
                                    std::move(observed),
                                    std::move(contributions),
                                    prompt::RuntimePlacement::history,
                                    std::move(policy),
                                    std::move(surface),
                                    recipe_->limits,
                                    recipe_->timeout_ms,
                                    recipe_->stream,
                                    true,
                                    false,
                                    {},
                                    std::move(tools),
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
        return on_owner() && sink_ && !active_ && !pending_ && !side_ && !catalogue_done_ &&
               sink_->maintenance_notice(std::move(route), std::move(done));
    }
    CacheNoticeSubmission cache_notice(channel::UserRoute route, CacheNoticeProjection value,
                                       std::function<void(bool)> done) noexcept {
        if (!on_owner() || !sink_ || !done)
            return CacheNoticeSubmission::absent;
        if (std::holds_alternative<CacheNoticeCard>(value) &&
            (active_ || pending_ || side_ || catalogue_done_))
            return CacheNoticeSubmission::absent;
        // Withdrawal is a physical retirement obligation, even during a new turn.
        return sink_->cache_notice(std::move(route), std::move(value), std::move(done));
    }
    CacheNoticeSubmission cache_hot_result(channel::UserRoute route, CacheHotResult value,
                                           std::optional<CompactProposalDraft> proposal,
                                           std::function<void(bool)> done) noexcept {
        if (!on_owner() || !sink_ || !done || active_ || pending_ || side_ || catalogue_done_)
            return CacheNoticeSubmission::absent;
        return sink_->cache_hot_result(std::move(route), std::move(value), std::move(proposal),
                                       std::move(done));
    }
    void quiesce(std::function<void()> joined) noexcept {
        if (!on_owner() || !joined)
            return;
        sink_->quiesce();
        joined = [this, done = std::move(joined)]() mutable {
            if (tool_port_)
                tool_port_->quiesce(std::move(done));
            else
                done();
        };
        if (side_ && side_->batch) {
            catalogue_join_ = std::move(joined);
            (void)stop_side(side_->binding, side_->message);
        } else if (side_ && side_wait_) {
            catalogue_join_ = std::move(joined);
            if (auto error = owner_->stop(side_wait_->ticket))
                side_->stop_failure = failure(*error, Extent::uncertain);
        } else if (catalogue_done_)
            catalogue_join_ = std::move(joined);
        else
            joined();
    }
    Enqueue submit(Effect effect) noexcept {
        if (!on_owner())
            return Enqueue::closed;
        if (catalogue_done_ || identity_wait_ || pending_ || paid_cancel_ ||
            (waiting_ && !poisoned_))
            return Enqueue::full;
        auto ticket = std::visit([](auto const& request) { return request.ticket; }, effect);
        if (!ticket.sequence || !ticket.owner.generation || ticket.sequence <= last_sequence_)
            return Enqueue::duplicate;
        if (active_ && !same(active_->lease, ticket.owner))
            return Enqueue::invalid;
        if (!active_ && !std::holds_alternative<Request<Open>>(effect) &&
            !std::holds_alternative<Request<OpenBackground>>(effect))
            return Enqueue::invalid;
        last_sequence_ = ticket.sequence;
        pending_ = std::move(effect);
        if (poisoned_) {
            fault_pending(
                {FaultKind::unavailable, Extent::uncertain, "native dialogue owner faulted"});
            return Enqueue::queued;
        }
        if (auto* open = std::get_if<Request<Open>>(&*pending_)) {
            if (active_)
                fault_pending({FaultKind::stale, Extent::not_applied, "existing native record"});
            else
                begin(*open);
        } else if (auto* background = std::get_if<Request<OpenBackground>>(&*pending_)) {
            if (active_)
                fault_pending({FaultKind::stale, Extent::not_applied, "existing native record"});
            else
                begin_observation(std::move(background->input.opening), background->ticket.owner);
        } else if (std::holds_alternative<Request<CloseTurn>>(*pending_)) {
            // A failed or interrupted model round can have a committed Compact
            // proposal too. Retry its staged owner data before final closure.
            auto admitted = active_ ? sink_->retry_compact_proposals(
                                          active_->binding, active_->message,
                                          [this, ticket] {
                                              if (pending_) {
                                                  auto* work =
                                                      std::get_if<Request<CloseTurn>>(&*pending_);
                                                  if (work && same(work->ticket, ticket))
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
                const bool manual = active_->lease.kind == TurnKind::chat &&
                                    !active_->stop_latched &&
                                    sink_->compact_pending(active_->binding, active_->message);
                ++active_->round_index;
                preflight_fence(settled->ticket, finalizing, manual);
            } else
                fault_pending({FaultKind::stale, Extent::not_applied,
                               "no exact native opening or sealed batch"});
        } else if (auto* interject = std::get_if<Request<Interject>>(&*pending_)) {
            auto ticket_opt = [&]() -> std::optional<DialogueTicket> {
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
                for (auto const& item : interject->input.prefix)
                    values.push_back(
                        {item.message_id, item.text ? *item.text : std::string{}, *now});
                auto count = values.size();
                auto clarified = owner_->clarify(*ticket_opt, std::move(values), std::move(*now));
                if (auto* error = std::get_if<DialogueFault>(&clarified)) {
                    auto mapped = failure(*error, Extent::not_applied);
                    diagnose(*error);
                    fault_pending(std::move(mapped));
                } else {
                    if (std::get<DialogueClarified>(clarified).changed)
                        for (auto const& item : interject->input.prefix)
                            input_admitted(item.message_id);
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
                turn_event_["round"] = active_->round_index + 1;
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
            auto const& text = present->input.text;
            if (!active_->batch || !active_->batch->mid_text ||
                text.value != active_->batch->mid_text->value ||
                text.source.response != active_->batch->mid_text->source.response ||
                text.source.bytes != active_->batch->mid_text->source.bytes)
                fault_pending(
                    {FaultKind::stale, Extent::not_applied, "no exact native mid-text update"});
            else {
                std::string body;
                body.reserve(text.source.bytes);
                for (auto const& part : text.source.response->message.parts)
                    if (auto* segment = std::get_if<ir::Text>(&part))
                        body += segment->text;
                active_->batch->mid_text.reset();
                if (body.size() != text.source.bytes)
                    fault_pending(
                        {FaultKind::schema, Extent::not_applied, "native mid-text extent changed"});
                else if (!sink_->finish_tool_message(
                             {active_->binding, active_->message, std::move(body)}))
                    fault_pending({FaultKind::outbox_rejected, Extent::not_applied,
                                   "native tool message presentation rejected"});
                else
                    complete<PresentUpdate>(UpdatePresented{});
            }
        } else if (auto* invoke = std::get_if<Request<Invoke>>(&*pending_)) {
            auto const& pos = invoke->input.position;
            if (!tool_port_ || !active_->batch ||
                invoke->input.batch.value != active_->batch->batch_id ||
                pos.index != active_->batch->recorded ||
                pos.count != active_->batch->calls.size() ||
                pos.index >= active_->batch->calls.size() ||
                active_->batch->calls[pos.index].call_id != invoke->input.id.value)
                fault_pending({FaultKind::stale, Extent::not_applied, "no exact native tool call"});
            else {
                auto const& locator = active_->batch->calls[pos.index];
                if (locator.part_index >= active_->batch->response->message.parts.size() ||
                    !std::holds_alternative<ir::ToolCall>(
                        active_->batch->response->message.parts[locator.part_index]))
                    fault_pending({FaultKind::schema, Extent::not_applied,
                                   "native tool call locator invalid"});
                else {
                    submit_tool(invoke->ticket, locator.part_index, pos);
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
            auto& text = reply->input.text;
            if (!closing || !closing->round_point || !active_->text ||
                text.value != active_->text->value ||
                text.source.response != active_->text->source.response ||
                text.source.bytes != active_->text->source.bytes)
                fault_pending(
                    {FaultKind::stale, Extent::not_applied, "no exact sealed native answer"});
            else {
                auto ticket = std::get<Request<Reply>>(*pending_).ticket;
                auto admitted = sink_->retry_compact_proposals(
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
    void cancel_generation(Ticket const& ticket) noexcept {
        if (!on_owner() || !pending_)
            return;
        if (auto* work = std::get_if<Request<Compact>>(&*pending_);
            work && same(work->ticket, ticket)) {
            if (identity_wait_)
                auto_cancelled_ = true;
            return;
        }
        if (!waiting_)
            return;
        auto* work = std::get_if<Request<Generate>>(&*pending_);
        if (work && same(work->ticket, ticket))
            if (auto error = owner_->stop(waiting_->ticket))
                diagnose(std::move(*error));
    }
    void stop_latched(Lease const& lease) noexcept {
        if (!on_owner() || !active_ || !same(active_->lease, lease))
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
        for (auto& watch : watches_) {
            if (!watch)
                continue;
            if (auto code = uv_poll_stop(&watch->handle); code)
                watch_failure = code;
            auto* detached = watch.release();
            uv_close(reinterpret_cast<uv_handle_t*>(&detached->handle),
                     [](uv_handle_t* handle) { delete static_cast<Watch*>(handle->data); });
        }
        // If a physical watch failed, the explicit close remains unconfirmed.
        // Destroy the domain on its owning thread: lane destructors join actual
        // admitted work, but this does not invent a logical closure or replay it.
        end_event("interrupted");
        active_.reset();
        waiting_.reset();
        pending_.reset();
        auto receipt = owner_->close();
        if ((watch_failure || side_watch_failed_) && receipt.closed)
            receipt = {false, DialogueFault{DialogueCode::invariant}};
        std::optional<DialogueTextDiagnostic> detached;
        if (receipt.failure) {
            detached = diagnostic(*receipt.failure);
            sink_->diagnose(*detached);
            // The actual detached evidence survives SO retirement; do not
            // export a model-owned diagnostic frame pin in the close receipt.
            receipt.failure = DialogueFault{receipt.failure->code};
        }
        tool_port_.reset();
        recipe_.reset();
        owner_.reset();
        return {std::move(receipt), std::move(sink_), std::move(detached), unresolved_control_};
    }
};
DialogueTextEffects::DialogueTextEffects() : impl_(std::make_unique<Impl>()) {}
DialogueTextEffects::~DialogueTextEffects() = default;
bool DialogueTextEffects::attach(uv_loop_s& loop, std::unique_ptr<DialogueOwner> owner,
                                 DialogueTextRecipe recipe,
                                 std::unique_ptr<DialogueTextSink> sink) noexcept {
    auto generation = recipe.policy.generation;
    return impl_->attach(loop, std::move(owner), generation, std::move(recipe), std::move(sink));
}
bool DialogueTextEffects::attach(uv_loop_s& loop, std::unique_ptr<DialogueOwner> owner,
                                 std::uint64_t generation, std::optional<DialogueTextRecipe> recipe,
                                 std::unique_ptr<DialogueTextSink> sink) noexcept {
    return impl_->attach(loop, std::move(owner), generation, std::move(recipe), std::move(sink));
}
Enqueue DialogueTextEffects::catalogue(ResidentControlWork input,
                                       CatalogueControlDone done) noexcept {
    return impl_->catalogue(std::move(input), std::move(done));
}
Enqueue DialogueTextEffects::cancel_paid(
    model::PaidHeartbeatCancel value,
    std::function<void(std::optional<model::PaidHeartbeatCancelReceipt>)> done) noexcept {
    return impl_->cancel_paid(std::move(value), std::move(done));
}
DialogueHotCancel
DialogueTextEffects::cancel_hot_compact(model::budget::PaidHotCompact permit) noexcept {
    return impl_->cancel_hot_compact(std::move(permit));
}
std::optional<channel::UserRoute> DialogueTextEffects::invocation_route(std::string turn) const {
    return impl_->invocation_route(std::move(turn));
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
    return impl_->capture_text_endpoint(std::move(query), std::move(done));
}
Enqueue DialogueTextEffects::isolated_text(IsolatedText input, TextOperation operation,
                                           TextRunDone done) noexcept {
    return impl_->isolated_text(std::move(input), operation, std::move(done));
}
Enqueue DialogueTextEffects::begin_side(DialogueTextDelivery input,
                                        DialogueSideDone done) noexcept {
    return impl_->begin_side(std::move(input), std::move(done));
}
bool DialogueTextEffects::stop_side(std::string binding, std::string message) noexcept {
    return impl_->stop_side(std::move(binding), std::move(message));
}
bool DialogueTextEffects::maintenance_notice(channel::UserRoute route,
                                             std::function<void(bool)> done) noexcept {
    return impl_->maintenance_notice(std::move(route), std::move(done));
}
CacheNoticeSubmission DialogueTextEffects::cache_notice(channel::UserRoute route,
                                                        CacheNoticeProjection value,
                                                        std::function<void(bool)> done) noexcept {
    return impl_->cache_notice(std::move(route), std::move(value), std::move(done));
}
CacheNoticeSubmission
DialogueTextEffects::cache_hot_result(channel::UserRoute route, CacheHotResult value,
                                      std::optional<CompactProposalDraft> proposal,
                                      std::function<void(bool)> done) noexcept {
    return impl_->cache_hot_result(std::move(route), std::move(value), std::move(proposal),
                                   std::move(done));
}
void DialogueTextEffects::quiesce(std::function<void()> joined) noexcept {
    impl_->quiesce(std::move(joined));
}
DialogueTextDetach DialogueTextEffects::detach_sink() noexcept {
    return impl_->detach_sink();
}
DialogueClose DialogueTextEffects::detach() noexcept {
    return detach_sink().dialogue;
}
bool DialogueTextEffects::bind_auto_profile(AutoProfilePort port) {
    return impl_->bind_auto_profile(std::move(port));
}
prompt::ToolGuidance DialogueTextEffects::tool_guidance() const {
    return impl_->tool_guidance();
}
void DialogueTextEffects::fire_core_event(std::string topic, ir::Json event) {
    impl_->fire_core_event(std::move(topic), std::move(event));
}
std::uint64_t DialogueTextEffects::subscribe_core_events(ObservationPort sink) {
    return impl_->subscribe_core_events(std::move(sink));
}
void DialogueTextEffects::unsubscribe_core_events(std::uint64_t id) {
    impl_->unsubscribe_core_events(id);
}
bool DialogueTextEffects::bind_failure_observer(TurnFailureObserver observer) {
    return impl_->bind_failure_observer(std::move(observer));
}
bool DialogueTextEffects::bind_tool_port(std::unique_ptr<ToolExecutionPort> port) {
    return impl_->bind_tool_port(std::move(port));
}
bool DialogueTextEffects::supports_compaction() const noexcept {
    return impl_->supports_compaction();
}
Enqueue DialogueTextEffects::submit(Effect effect) noexcept {
    return impl_->submit(std::move(effect));
}
void DialogueTextEffects::cancel_generation(Ticket const& ticket) noexcept {
    impl_->cancel_generation(ticket);
}
void DialogueTextEffects::stop_latched(Lease const& lease) noexcept {
    impl_->stop_latched(lease);
}
}
