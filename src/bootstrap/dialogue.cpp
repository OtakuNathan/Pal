#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "pal_native/transfer.hpp"
#include "../execution/tool_activity.hpp"
#include "dialogue.hpp"
#include "passive_prompt.hpp"
#include "semantic_compact.hpp"
#include "opaque_compact.hpp"
#include "../prompt/model_projection.hpp"
#include "../prompt/transient_projection.hpp"
#include "../model/usage_observation.hpp"
#include "../prompt/switch_projection.hpp"
#include "pal_native/model_host_port.hpp"
#include "../detail/serial_number.hpp"
#include "pal_native/thread_affinity.hpp"
#include <span>
#include "pal_native/drain.hpp"
#include "pal_native/read_range.hpp"
#include <chrono>
#include <charconv>
#include <ctime>
#include <cstdio>
#include <limits>
#define SM_DEF "dialogue_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "side_question_phase.inc"
#include "jacquard/machine.hpp"

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native dialogue composition requires exception-disabled compilation
#endif

namespace pal::native_v1::bootstrap {
namespace h = history;
namespace m = model;
namespace p = persistence;
namespace pr = prompt;
std::optional<std::string> dialogue_timestamp() {
    auto now = std::time(nullptr);
    std::tm time{};
    char buffer[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &time) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time))
        return {};
    return std::string(buffer);
}
namespace {
struct Phase final : jacquard::DialoguePhase::Machine<Phase> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Phase::validate_rulebook());
using S = Phase::State;
using E = Phase::Event;
std::uint64_t session_identity() noexcept {
    static detail::SerialIssuer const next;
    return next.next().value_or(0);
}
DialogueFault fault(DialogueCode code) {
    return {code, {}};
}
template <class T> DialogueFault fault(DialogueCode code, T evidence) {
    return {code, DialogueEvidence(transfer::move(evidence))};
}
ir::Json observation_payload(std::string id, std::string text,
                             execution::ObservationCapture* capture) {
    auto parts = ir::Json::array({{{"kind", "text"}, {"text", transfer::move(text)}}});
    auto metadata = ir::Json::object();
    if (*capture) {
        for (auto part : transfer::Drain{std::exchange((*capture)->parts, {})})
            parts.push_back({{"kind", "text"}, {"text", transfer::move(part)}});
        for (auto ref = (*capture)->snapshots.begin(); ref != (*capture)->snapshots.end(); ++ref)
            metadata["result_snapshots"].push_back({{"snapshot_id", ref->snapshot_id},
                                                    {"path", ref->path},
                                                    {"digest", ref->digest},
                                                    {"size_bytes", ref->size_bytes},
                                                    {"origin_call_id", ref->origin_call_id},
                                                    {"coverage", ref->coverage}});
    }
    return {{"role", "user"},
            {"parts", transfer::move(parts)},
            {"state", "complete"},
            {"message_id", transfer::move(id)},
            {"semantic_kind", "runtime_context_artifact"},
            {"prompt_region", "active_history"},
            {"metadata", transfer::move(metadata)},
            {"replay", nullptr}};
}
void collect_observation(std::vector<ir::SnapshotRef>* out, execution::ObservationCapture capture) {
    if (capture)
        for (auto ref : transfer::Drain{std::exchange(capture->snapshots, {})})
            out->push_back(transfer::move(ref));
}
DialogueFault history_fault(h::TableOutcome value) {
    return fault(DialogueCode::history, value);
}
DialogueFault model_fault(m::Failure value) {
    return fault(DialogueCode::model, transfer::move(value));
}
RecoveryEvidence recovery_evidence(ColdRestoreResult value) {
    return {value.code,
            value.sequence,
            value.journal_failure,
            value.manifest_failure,
            value.metadata_failure,
            value.history_failure,
            value.cut_failure,
            transfer::move(value).manifest};
}
bool valid_identity(std::string_view value) noexcept {
    return !value.empty() && value.find_first_not_of(" \t\r\n\v\f") != value.npos &&
           value.find('\0') == value.npos && ir::valid_utf8(value);
}
bool archive_complete(MemoryArchiveReconcileJoin const* value) noexcept {
    namespace archive = p::archive_outbox;
    return value->transport.ok() && value->checkpoint.ok() && value->archive &&
           value->archive->stage == archive::ReconcileStage::complete &&
           value->archive->receipt.code == archive::Code::ok && !value->archive->receipt.system &&
           !value->archive->receipt.cleanup;
}
bool text_only(ir::ResponseRef const response, bool isolated) noexcept {
    const bool truncated = isolated && response && response->finish_reason == ir::Finish::length;
    if (!response || (!truncated && response->finish_reason != ir::Finish::stop) ||
        response->message.role != ir::Role::assistant ||
        response->message.state != ir::State::complete)
        return false;
    bool text = false;
    for (auto part = response->message.parts.cbegin(); part != response->message.parts.cend();
         ++part) {
        if (auto* item = std::get_if<ir::Text>(&*part))
            text |= !item->text.empty();
        else if (!std::holds_alternative<ir::Reasoning>(*part))
            return false;
    }
    return text || truncated;
}
std::optional<std::vector<ir::ToolCallLocator>> extract_tool_calls(ir::ResponseRef const response) {
    if (!response || response->message.role != ir::Role::assistant ||
        response->message.state != ir::State::complete)
        return {};
    std::vector<ir::ToolCallLocator> calls;
    std::set<std::string_view> seen;
    for (std::size_t i = 0; i < response->message.parts.size(); ++i) {
        auto const* part = &response->message.parts[i];
        if (auto* call = std::get_if<ir::ToolCall>(part)) {
            if (!valid_identity(call->call_id) || !valid_identity(call->name) ||
                !call->arguments.is_object() || !seen.insert(call->call_id).second)
                return {};
            calls.push_back({call->call_id, i});
        } else if (!std::holds_alternative<ir::Text>(*part) &&
                   !std::holds_alternative<ir::Reasoning>(*part))
            return {};
    }
    return calls;
}
bool valid_tool_or_text_response(ir::ResponseRef const response) {
    if (!response || response->message.role != ir::Role::assistant ||
        response->message.state != ir::State::complete)
        return false;
    auto calls = extract_tool_calls(response);
    if (!calls)
        return false;
    if (!calls->empty())
        return response->finish_reason == ir::Finish::tool_calls ||
               response->finish_reason == ir::Finish::stop;
    return text_only(response, false);
}
constexpr char finalization_directive_text[] =
    "Tool execution has been terminated. Use existing observations only and produce a pure text final reply.";
constexpr char default_finalization_fallback[] =
    "I stopped the tool loop to avoid getting stuck and can only provide a text-only final reply.";
ir::ResponseRef make_fallback_answer(std::string message_id, std::string text) {
    ir::Response response{};
    response.message.role = ir::Role::assistant;
    response.message.message_id.assign(transfer::move(message_id));
    response.message.state = ir::State::complete;
    response.message.semantic_kind.assign("assistant_reply");
    response.message.parts.emplace_back(ir::Text{transfer::move(text)});
    response.finish_reason = ir::Finish::stop;
    auto sealed = ir::NativeValues::seal_response(transfer::move(response));
    if (std::holds_alternative<ir::ResponseRef>(sealed))
        return std::get<ir::ResponseRef>(transfer::move(sealed));
    return {};
}
bool text_contributions(std::span<pr::EpochContribution const> sources) noexcept {
    for (auto source = sources.begin(); source != sources.end(); ++source)
        if (source->context) {
            auto const* context = &*source->context;
            if (!context->body.empty())
                return false;
            for (auto part = context->body_parts.cbegin(); part != context->body_parts.cend();
                 ++part)
                if (!std::holds_alternative<ir::Text>(*part))
                    return false;
        }
    return true;
}
// The ordinary and side one-shot text paths interpret the same actual
// model observation. Only their publication/physical slot owners differ.
struct TextWave {
    bool more;
    std::optional<m::TextDelta> delta{};
};
TextWave reduce_text_observation(DialogueTurn* report, ir::ResponseRef* staged, m::Observed value,
                                 bool tools_enabled, bool isolated) {
    if (!std::holds_alternative<m::HostObservation>(value)) {
        report->failure.emplace(fault(DialogueCode::unsupported_response));
        return {false};
    }
    auto semantic = std::get<m::HostObservation>(transfer::move(value)).value;
    if (std::holds_alternative<m::Completed>(semantic)) {
        auto result = std::get<m::Completed>(transfer::move(semantic));
        report->extent = m::Extent::submitted;
        bool valid = tools_enabled ? valid_tool_or_text_response(result.response)
                                   : text_only(result.response, isolated);
        if (valid)
            lease::access::make_rw(*staged).assign(transfer::move(result).response);
        else
            report->failure.emplace(fault(DialogueCode::unsupported_response));
        return {false};
    }
    if (std::holds_alternative<m::Failure>(semantic)) {
        auto error = std::get<m::Failure>(transfer::move(semantic));
        report->extent = error.extent;
        report->failure.emplace(model_fault(transfer::move(error)));
        return {false};
    }
    if (std::holds_alternative<m::Cancelled>(semantic)) {
        report->cancelled = true;
        return {false};
    }
    if (auto* activity = std::get_if<m::Activity>(&semantic)) {
        if (activity->wire_send || activity->http_status || activity->first_socket_frame)
            report->extent = m::Extent::submitted;
        return {true};
    }
    if (std::holds_alternative<m::TextDelta>(semantic)) {
        report->extent = m::Extent::submitted;
        return {true, std::get<m::TextDelta>(transfer::move(semantic))};
    }
    if (std::holds_alternative<m::ReasoningDelta>(semantic)) {
        report->extent = m::Extent::submitted;
        return {true};
    }
    if (tools_enabled && std::holds_alternative<m::ToolDelta>(semantic)) {
        report->extent = m::Extent::submitted;
        return {true};
    }
    if (auto* item = std::get_if<m::ItemCommitted>(&semantic);
        item && (item->kind == m::ItemKind::message || item->kind == m::ItemKind::reasoning ||
                 (tools_enabled && item->kind == m::ItemKind::tool_call))) {
        report->extent = m::Extent::submitted;
        return {true};
    }
    report->failure.emplace(fault(DialogueCode::unsupported_response));
    return {false};
}

// Independent owner-affine side slot. Its only cross-lane authority is
// the existing Model Host's bounded native operation credit.
struct SideStep {
    DialogueStep value;
    std::optional<m::usage::Reply> accounting{};
    std::optional<m::cache_status::Observation> cache{};
};
class SideOwner {
    struct Machine final : jacquard::SideQuestionPhase::Machine<Machine> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Machine::validate_rulebook());
    using S = Machine::State;
    using E = Machine::Event;
    Machine phase_;
    const std::uint64_t session_ = session_identity();
    std::uint64_t next_ = 1;
    struct Pending {
        DialogueWait wait;
        m::ModelAsyncTicket local;
    };
    std::optional<Pending> pending_;
    struct Current {
        pr::TransientProjection projection;
        std::string response;
        std::uint32_t timeout;
        bool streaming;
        DialogueTurn report;
        bool stop = false;
        std::optional<m::HostNumber> stream{};
        ir::ResponseRef staged{};
        bool prompt_debug = false;
        m::HumanGenerateKind kind = m::HumanGenerateKind::side_question;
        bool measure_only = false;
        std::size_t round = 0;
        std::optional<DialogueTicket> batch{};
        std::set<std::string> seen_calls{};
    };
    std::optional<Current> current_;
    template <E Event, class Input>
    std::variant<DialogueWait, DialogueFault> arm(m::ModelHostPort* model,
                                                  DialogueOperation operation, Input input) {
        if (!session_ || next_ >= std::numeric_limits<std::uint64_t>::max())
            return fault(DialogueCode::exhausted);
        auto receipt = model->begin_native_async(m::ModelAsyncInput(transfer::move(input)));
        if (!receipt.status)
            return fault(DialogueCode::model, receipt.status);
        DialogueWait waiting{{session_, next_++, operation}, receipt.fd};
        pending_.emplace(Pending{waiting, receipt.ticket});
        if (!phase_.dispatch<Event>())
            return fault(DialogueCode::invariant);
        return waiting;
    }
    SideStep finish(bool healthy, std::optional<m::usage::Reply> accounting) {
        if (pending_ || !current_)
            return {fault(DialogueCode::invariant)};
        auto* turn = &*current_;
        if (healthy && turn->stream)
            return {fault(DialogueCode::invariant)};
        if (turn->stop)
            turn->report.cancelled = true;
        if (healthy && turn->staged && !turn->report.failure && !turn->report.cancelled &&
            turn->report.joined)
            lease::access::make_rw(turn->report.response).assign(std::exchange(turn->staged, {}));
        else if (healthy && !turn->report.failure && !turn->report.cancelled &&
                 !turn->report.measured_input)
            turn->report.failure.emplace(fault(DialogueCode::invariant));
        if (!(healthy ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Fault>()))
            return {fault(DialogueCode::invariant)};
        if (turn->stream)
            turn->report.outstanding_stream.emplace(*turn->stream);
        else
            turn->report.outstanding_stream.reset();
        auto report = std::exchange(turn->report, {});
        current_.reset();
        return {transfer::move(report), transfer::move(accounting)};
    }
    SideStep finish(bool healthy) {
        return finish(healthy, {});
    }

    SideStep fail_before_stream(DialogueFault error) {
        current_->report.failure.emplace(transfer::move(error));
        return finish(true);
    }
    SideStep join(m::ModelHostPort* model) {
        auto* turn = &*current_;
        auto result =
            arm<E::Join>(model, DialogueOperation::join,
                         m::AsyncHumanClose{*turn->stream, turn->prompt_debug,
                                            turn->prompt_debug ? turn->staged : ir::ResponseRef{},
                                            turn->report.extent,
                                            turn->prompt_debug ? turn->response : std::string{}});
        if (std::holds_alternative<DialogueFault>(result)) {
            turn->report.cleanup.emplace(std::get<DialogueFault>(transfer::move(result)));
            return finish(false);
        }
        return {std::get<DialogueWait>(transfer::move(result))};
    }
    SideStep observe(m::ModelHostPort* model, std::optional<m::TextDelta> delta) {
        auto* turn = &*current_;
        auto result = arm<E::Observe>(model, DialogueOperation::observe,
                                      m::AsyncObserve{*turn->stream, turn->streaming});
        if (std::holds_alternative<DialogueFault>(result)) {
            turn->report.failure.emplace(std::get<DialogueFault>(transfer::move(result)));
            return join(model);
        }
        auto wait = std::get<DialogueWait>(transfer::move(result));
        if (!turn->stop && delta)
            wait.delta.emplace(transfer::move(delta).value());
        return {transfer::move(wait)};
    }
    SideStep prepared(m::ModelHostPort* model, m::HostCataloguePrepared value) {
        auto* turn = &*current_;
        if (turn->stop)
            return finish(true);
        const auto estimate =
            value.prepared ? value.prepared->budget.count.plan.measured.estimate : 0;
        auto bound = turn->projection.bind(transfer::move(value), turn->timeout, turn->streaming);
        if (std::holds_alternative<h::TableOutcome>(bound))
            return fail_before_stream(
                history_fault(std::get<h::TableOutcome>(transfer::move(bound))));
        if (std::holds_alternative<m::Failure>(bound))
            return fail_before_stream(model_fault(std::get<m::Failure>(transfer::move(bound))));
        if (std::holds_alternative<m::HostCataloguePrepared>(bound))
            return fail_before_stream(fault(
                DialogueCode::model, std::get<m::HostCataloguePrepared>(transfer::move(bound))));
        if (turn->measure_only) {
            turn->report.measured_input.emplace(estimate);
            return finish(true);
        }
        auto result = arm<E::Open>(
            model, DialogueOperation::open,
            m::BoundHumanGenerate{{std::get<m::BoundGenerateOpening>(transfer::move(bound)),
                                   turn->response, turn->streaming},
                                  turn->kind,
                                  turn->prompt_debug});
        if (std::holds_alternative<DialogueFault>(result))
            return fail_before_stream(std::get<DialogueFault>(transfer::move(result)));
        turn->report.extent = m::Extent::unknown;
        return {std::get<DialogueWait>(transfer::move(result))};
    }
    SideStep opened(m::ModelHostPort* model, m::HostGenerateResult value) {
        auto* turn = &*current_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            turn->report.extent = error->extent;
            return fail_before_stream(model_fault(std::get<m::Failure>(transfer::move(value))));
        }
        if (std::holds_alternative<m::MountReply>(value)) {
            turn->report.extent = m::Extent::not_submitted;
            return fail_before_stream(
                fault(DialogueCode::model, std::get<m::MountReply>(transfer::move(value))));
        }
        auto accepted = std::get<m::HostOpened>(transfer::move(value));
        turn->report.debug_failure = accepted.debug_failure;
        turn->stream.emplace(accepted.id);
        bool resident = turn->kind == m::HumanGenerateKind::side_question;
        auto step = observe(model, {});
        if (resident)
            step.cache.emplace(m::cache_status::opened(transfer::move(accepted).evidence));
        return step;
    }
    SideStep observed(m::ModelHostPort* model, m::Observed value) {
        auto* turn = &*current_;
        auto wave = reduce_text_observation(&turn->report, &turn->staged, transfer::move(value),
                                            turn->projection.has_tools(),
                                            turn->kind == m::HumanGenerateKind::isolated_text);
        return wave.more ? observe(model, transfer::move(wave).delta) : join(model);
    }
    SideStep joined(m::HumanCloseReceipt value) {
        auto* turn = &*current_;
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(turn->report.debug_failure))
            turn->report.debug_failure = value.debug_failure;
        if (std::holds_alternative<m::Failure>(value.physical)) {
            turn->report.cleanup.emplace(
                model_fault(std::get<m::Failure>(transfer::move(value).physical)));
            return finish(false);
        }
        turn->report.joined.emplace(std::get<m::Joined>(std::exchange(value.physical, {})));
        turn->stream.reset();
        if (turn->projection.has_tools() && !turn->stop && !turn->report.failure &&
            !turn->report.cancelled && turn->staged) {
            auto calls = extract_tool_calls(turn->staged);
            if (!calls)
                turn->report.failure.emplace(fault(DialogueCode::unsupported_response));
            else if (!calls->empty()) {
                if (turn->round >= 8 || calls->size() > 32 - turn->seen_calls.size() ||
                    next_ == std::numeric_limits<std::uint64_t>::max())
                    turn->report.failure.emplace(fault(DialogueCode::exhausted));
                else
                    for (auto call = (*calls).cbegin(); call != (*calls).cend(); ++call)
                        if (!turn->seen_calls.insert(call->call_id).second)
                            turn->report.failure.emplace(fault(DialogueCode::invalid));
                if (!turn->report.failure) {
                    if (!phase_.dispatch<E::ReadBatch>())
                        return {fault(DialogueCode::invariant)};
                    turn->batch.emplace(
                        DialogueTicket{session_, next_++, DialogueOperation::record_tool});
                    auto report = std::exchange(turn->report, DialogueTurn{turn->report.turn});

                    turn->report.transient = true;
                    lease::access::make_rw(report.response).assign(turn->staged);
                    if (turn->batch)
                        report.side_batch.emplace(*turn->batch);
                    else
                        report.side_batch.reset();
                    lease::access::make_rw(report.side_calls).assign(transfer::move(calls).value());
                    return {transfer::move(report), transfer::move(value).accounting};
                }
            }
        }
        return finish(true, transfer::move(value).accounting);
    }

  public:
    SideStep resume(m::ModelHostPort* model, DialogueTicket ticket,
                    std::vector<ir::AuthoredToolResult> results, bool cancel) {
        if (!current_ || current_->batch != ticket || pending_ || phase_.state() != S::Tools)
            return {fault(DialogueCode::stale)};
        auto* turn = &*current_;
        if (cancel) {
            turn->stop = true;
            return finish(true);
        }
        auto calls = extract_tool_calls(turn->staged);
        if (!calls || calls->size() != results.size())
            return fail_before_stream(fault(DialogueCode::invalid));
        for (std::size_t i = 0; i < results.size(); ++i)
            if (results[i].value.call_id != (*calls)[i].call_id ||
                results[i].value.name !=
                    std::get<ir::ToolCall>(turn->staged->message.parts[(*calls)[i].part_index])
                        .name)
                return fail_before_stream(fault(DialogueCode::invalid));
        if (!turn->projection.append_round(turn->staged->message, transfer::move(results)))
            return fail_before_stream(fault(DialogueCode::prompt));
        turn->batch.reset();
        lease::access::make_rw(turn->staged).assign({});
        turn->response.assign(turn->report.turn + "-assistant-" + std::to_string(++turn->round));
        if (!phase_.dispatch<E::Resume>())
            return {fault(DialogueCode::invariant)};
        auto result =
            arm<E::Measure>(model, DialogueOperation::prepare, turn->projection.preparation());
        if (std::holds_alternative<DialogueFault>(result))
            return fail_before_stream(std::get<DialogueFault>(transfer::move(result)));
        return {std::get<DialogueWait>(transfer::move(result))};
    }
    [[nodiscard]] bool owns(DialogueTicket ticket) const noexcept {
        return session_ && ticket.session == session_;
    }
    [[nodiscard]] bool waiting(DialogueTicket ticket, int fd) const noexcept {
        return pending_ && pending_->wait.ticket == ticket && pending_->wait.fd == fd;
    }
    [[nodiscard]] bool busy() const noexcept {
        return current_.has_value() || pending_.has_value();
    }
    [[nodiscard]] bool faulted() const noexcept {
        return phase_.state() == S::Faulted;
    }
    [[nodiscard]] SideStep begin(m::ModelHostPort* model, pr::TransientProjection projection,
                                 std::string turn, std::string response, std::uint32_t timeout,
                                 bool stream, bool prompt_debug, m::HumanGenerateKind kind,
                                 bool measure_only) {
        if (busy() || phase_.state() != S::Idle)
            return {fault(DialogueCode::busy)};
        if (!phase_.dispatch<E::Begin>())
            return {fault(DialogueCode::invariant)};
        current_.emplace(Current{transfer::move(projection),
                                 transfer::move(response),
                                 timeout,
                                 stream,
                                 {transfer::move(turn)}});
        current_->report.transient = true;
        current_->prompt_debug = prompt_debug;
        current_->kind = kind;
        current_->measure_only = measure_only;
        auto result =
            arm<E::Measure>(model, DialogueOperation::prepare, current_->projection.preparation());
        if (std::holds_alternative<DialogueFault>(result))
            return fail_before_stream(std::get<DialogueFault>(transfer::move(result)));
        return {std::get<DialogueWait>(transfer::move(result))};
    }
    [[nodiscard]] std::optional<DialogueFault> stop(DialogueTicket ticket) {
        if (!pending_ || pending_->wait.ticket != ticket)
            return fault(DialogueCode::stale);
        if (!current_)
            return fault(DialogueCode::invariant);
        current_->stop = true;
        return {};
    }
    [[nodiscard]] SideStep advance(m::ModelHostPort* model, DialogueTicket ticket) {
        if (!pending_ || pending_->wait.ticket != ticket)
            return {fault(DialogueCode::stale)};
        auto value = model->take_native_async(pending_->local);
        if (!value.status)
            return {fault(DialogueCode::model, value.status)};
        if (!value.value)
            return {pending_->wait};
        pending_.reset();
        switch (ticket.operation) {
        case DialogueOperation::prepare:
            if (std::holds_alternative<m::HostCataloguePrepared>(*value.value))
                return prepared(
                    model, std::get<m::HostCataloguePrepared>(transfer::move(value).value.value()));
            break;
        case DialogueOperation::open:
            if (std::holds_alternative<m::HostGenerateResult>(*value.value))
                return opened(model,
                              std::get<m::HostGenerateResult>(transfer::move(value).value.value()));
            break;
        case DialogueOperation::observe:
            if (std::holds_alternative<m::Observed>(*value.value))
                return observed(model, std::get<m::Observed>(transfer::move(value).value.value()));
            break;
        case DialogueOperation::join:
            if (std::holds_alternative<m::HumanCloseReceipt>(*value.value))
                return joined(std::get<m::HumanCloseReceipt>(transfer::move(value).value.value()));
            break;
        default:
            break;
        }
        current_->report.cleanup.emplace(fault(DialogueCode::invariant));
        return finish(false);
    }
};

}
class DialogueOwner::Impl {
    ThreadAffinity owner_;
    const std::uint64_t session_ = session_identity();
    std::uint64_t next_ = 1;
    Phase phase_;
    SideOwner side_;
    bool prompt_debug_ = false;
    std::unique_ptr<MemoryCheckpoint> journal_;
    std::string repair_root_;
    std::unique_ptr<personal_semantics::Store> personal_store_;
    std::optional<personal_semantics::Snapshot> personal_;
    std::optional<personal_semantics::PendingSettlement> pending_personal_;
    std::unique_ptr<m::ModelHostPort> model_;
    // Startup plan and the published state-only graph are distinct owners.
    std::unique_ptr<PassiveCheckpointPlan> passive_plan_;
    std::unique_ptr<PassiveCheckpointModules> passive_modules_;
    std::optional<DialogueFault> graph_fault_;
    struct ResetPermit {
        DialogueResetOffer offer;
        pr::EpochObservation epoch;
        std::chrono::steady_clock::time_point expires;
    };
    std::optional<ResetPermit> reset_offer_;
    std::unique_ptr<PassiveCheckpointModules> reset_candidate_, cleanup_candidate_;
    bool reset_clear_personal_ = false;
    std::variant<PassiveContributions, DialogueFault> capture_modules() {
        if (!passive_modules_)
            return fault(DialogueCode::invariant);
        auto captured = passive_modules_->capture();
        if (std::holds_alternative<PassiveModuleFault>(captured))
            return fault(DialogueCode::module_state,
                         std::get<PassiveModuleFault>(transfer::move(captured)));
        return std::get<PassiveContributions>(transfer::move(captured));
    }
    std::optional<DialogueFault> bind_turn_captures() {
        if (!turn_ || turn_->captures.empty())
            return {};
        if (!passive_plan_ || !passive_modules_ || !memory_)
            return fault(DialogueCode::invariant);
        auto key = memory_->read()->capture_key(turn_->input.turn);
        if (!key.first || !key.second)
            return fault(DialogueCode::reference_owner);
        if (auto failed = passive_plan_->bind_turn_captures(
                &*passive_modules_, key.first, {turn_->input.turn, key.second, turn_->captures}))
            return fault(DialogueCode::module_state, *transfer::move(failed));
        return {};
    }
    std::variant<PassiveCheckpointCapture, DialogueFault> capture_checkpoint_modules() {
        if (!passive_modules_)
            return fault(DialogueCode::invariant);
        if (auto error = bind_turn_captures())
            return *transfer::move(error);
        auto captured = passive_modules_->capture_checkpoint();
        if (std::holds_alternative<PassiveModuleFault>(captured))
            return fault(DialogueCode::module_state,
                         std::get<PassiveModuleFault>(transfer::move(captured)));
        return std::get<PassiveCheckpointCapture>(transfer::move(captured));
    }
    struct Pending {
        DialogueWait wait;
        std::variant<std::uint64_t, m::ModelAsyncTicket> local;
    };
    std::optional<Pending> pending_;
    std::optional<DialogueStarted> starting_;
    struct Current {
        DialogueInput input;
        DialogueTurn report;
        h::TableNumber active{};
        bool record = false, stop = false, clarified = false;
        std::optional<pr::ModelProjection> projection{};
        std::optional<std::string> root_effort{};
        struct ReadyGeneration {
            DialogueTicket ticket;
            m::BoundGenerateOpening opening;
        };
        std::optional<ReadyGeneration> ready{};
        using CountOutcome = std::variant<m::budget::CountSettlement, DialogueFault>;
        // Only scalar facts survive the move of the prepared request into the model lane.
        struct BudgetFacts {
            m::budget::CountAction action;
            std::uint64_t estimate, growth, target;
            bool matched, uncertain, native_window;
        };
        std::optional<BudgetFacts> budget_facts{};
        std::uint64_t pending_input_tokens = 0;
        bool manual_compact = false;
        bool optional_compact = false;
        struct PendingCount {
            m::HostCataloguePrepared receipt;
            std::optional<CountOutcome> outcome;
        };
        std::optional<PendingCount> count{};
        std::optional<m::HostNumber> stream{};
        ir::ResponseRef staged{}, accepted{};
        bool prompt_debug = false;
        std::uint64_t round = 0;
        std::string sealed_round_through{};
        ir::ActiveInput side_round_prefix{};
        bool batch_round = false, finalization_only = false;
        std::uint64_t batch_id = 0;
        std::vector<ir::ToolCallLocator> expected_calls{};
        std::size_t recorded_calls = 0;
        std::optional<DialogueTicket> transformed{};
        // Per expected call, the context its tool declared; published together once the batch is complete.
        std::vector<std::vector<h::ToolContextBody>> tool_contexts{};
        std::vector<ir::SnapshotRef> captures{};
        std::string base_instructions{};
        std::optional<m::RetireCacheTurn> cache_retirement{};
        // The generated phase distinguishes Draft from ToolBatch and ClosingRecord.
        std::optional<DialogueTicket> completion{};
        std::optional<m::HostCataloguePrepared> pending_prepared{};
        std::string round_response_id() const {
            return round == 0 ? input.response_id
                              : input.response_id + "-r" + std::to_string(round);
        }
    };
    std::optional<Current> turn_;
    std::optional<DialogueFault> terminal_storage_fault_;
    struct CompactCurrent {
        DialogueCompactInput input;
        DialogueCompactReport report;
        pr::CompactProjection source;
        std::set<std::string> available_snapshots{};
        std::variant<std::monostate, SemanticCompactProjection, OpaqueCompactProjection>
            model_projection{};
        std::optional<m::HostNumber> stream{};
        ir::ResponseRef response{};
        std::variant<std::monostate, SemanticCompactCandidate, CompactOpaqueCandidate> candidate{};
        std::optional<m::compact::AttemptId> opaque_attempt{};
        bool run_open = false, opaque_submission_credit = false, opaque_carrier_submit = false;
        bool prompt_debug = false;
        std::optional<PassiveRetirementCandidate> retirement{};
        std::unique_ptr<PassiveCheckpointModules> cleanup_candidate{};
        std::optional<std::string> personal_epoch{};
    };
    std::optional<CompactCurrent> compact_;

    bool settings_bound_ = false, settings_observed_ = false;
    std::optional<std::string> observed_active_, observed_effort_;
    std::optional<m::settings::EffortRouteRules> effort_route_;
    m::usage::Observation usage_observed_;
    std::optional<m::cache_status::Observation> last_cache_;
    std::optional<std::string> cache_endpoint_;
    void observe_cache(m::cache_status::Observation observation) {
        if (observed_active_)
            cache_endpoint_.emplace(*observed_active_);
        else
            cache_endpoint_.reset();
        last_cache_.emplace(transfer::move(observation));
    }
    std::uint64_t public_generation_{};
    std::optional<std::vector<std::string>> public_summaries_;
    void observe_catalogue(m::HostCatalogReceipt const* receipt) {
        if (receipt->code != m::HostCatalogCode::ok)
            return;
        if (public_generation_ != receipt->generation)
            last_cache_.reset();
        public_generation_ = receipt->generation;
        if (receipt->public_summaries && receipt->public_summaries->size() == receipt->count)
            public_summaries_.emplace(*receipt->public_summaries);
        else
            public_summaries_.reset();
    }
    std::optional<m::keepalive::DeadlineKey> paid_key_;
    std::optional<m::ModelAsyncTicket> paid_cancel_, tool_capture_;
    struct SwitchIntent {
        DialogueSwitchRequest request;
        std::optional<std::string> expected_active;
    };
    std::optional<SwitchIntent> pending_proposal_;
    struct AdvicePermit {
        DialogueTicket ticket;
        m::HostBoundSelectionPrepare proposal;
        std::optional<DialogueSwitchRequest> handoff{};
        std::uint64_t history_budget = 0;
        m::SwitchStrategy strategy = m::SwitchStrategy::direct;
    };
    std::optional<AdvicePermit> advice_;
    struct HandoffCurrent {
        m::HostBoundSelectionPrepare proposal;
        DialogueSwitchRequest request;
        std::uint64_t history_budget;
        std::string timestamp;
        DialogueHandoffOptions options;
        m::SwitchStrategy strategy;
        ir::MessageBatch fixed{};
        DialogueHandoffReport report{};
    };
    std::optional<HandoffCurrent> handoff_;

    struct Publication {
        DialogueTicket ticket;
        std::string call_id;
        h::ToolRollbackPin rollback;
        std::vector<ir::SnapshotRef> captures;
        bool declared;
        std::size_t position;
    };

    struct PublishedResult {
        h::TableOutcome outcome;
        h::TableNumber token;
        h::ToolRollbackPin rollback{};
        std::size_t position{};
    };
    using Capture = std::variant<std::pair<pr::CompactProjection, ir::MessageBatch>, DialogueFault>;
    struct RepairedHistory {
        std::unique_ptr<PassiveCheckpointModules> modules;
        std::size_t interrupted;
    };
    // Only synchronous, typed operations cross the history Lease. The memory
    // graph stays with this dialogue even when model or storage work suspends.
    class WorkingHistory {
        std::unique_ptr<ColdMemory> state_;

      public:
        explicit WorkingHistory(std::unique_ptr<ColdMemory> state)
            : state_(transfer::move(state)) {}
        [[nodiscard]] std::variant<RepairedHistory, DialogueFault>
        recover(PassiveCheckpointPlan* passive_plan_, std::string_view repair_root_, p::Bytes shell,
                bool existed) {
            auto index = state_->records->index();
            if (!index.outcome)
                return history_fault(index.outcome);
            if (!passive_plan_)
                return fault(DialogueCode::invariant);
            // The detached graph does not confer permission to resume an old request.
            // Close active records as interrupted with the normal History repair rules.
            std::size_t interrupted = 0;
            for (auto key = index.keys.cbegin(); key != index.keys.cend(); ++key) {
                auto active = state_->records->is_active(key->id);
                if (!active.outcome)
                    return history_fault(active.outcome);
                if (!active.seen)
                    continue;
                h::CloseAction action{h::CloseKind::interrupt};
                action.reason.assign("resident process restart");
                action.repair_root.assign(repair_root_);
                auto prepared =
                    state_->records->prepare_record_action(key->id, transfer::move(action), false);
                if (!prepared.outcome)
                    return history_fault(prepared.outcome);
                if (!prepared.changed)
                    return fault(DialogueCode::invariant);
                auto published = state_->records->publish(prepared.ticket);
                if (!published)
                    return history_fault(published); // detached graph is discarded
                ++interrupted;
            }
            if (interrupted) {
                auto promoted = promote_closed_prefix(state_.get());
                if (!promoted.history || promoted.cut != h::Status::ok)
                    return fault(DialogueCode::history, transfer::move(promoted));
            }
            // Bind the actual surviving per-turn snapshot inventory only after the
            // interrupted-record repair has completed in the detached Memory graph.
            auto references = state_->records->initial_snapshot_references();
            if (!references.outcome)
                return history_fault(references.outcome);
            std::vector<SnapshotHistoryRecord> history;
            history.reserve(references.rows.size());
            for (auto row : transfer::Drain{transfer::move(references).rows}) {
                if (!std::holds_alternative<h::ToolReferencePin>(row))
                    return fault(DialogueCode::reference_owner);
                auto pin = std::get<h::ToolReferencePin>(transfer::move(row));
                if (!pin.value || pin.value->legacy)
                    return fault(DialogueCode::reference_owner);
                auto turn = state_->records->lookup(pin.value->turn_id);
                if (!turn.outcome || !turn.token.value)
                    return fault(DialogueCode::reference_owner);
                history.push_back({pin.value->turn_id, turn.token.value, pin.value->refs});
            }
            auto table = state_->records->identity();
            if (!table.outcome || !table.table)
                return fault(DialogueCode::reference_owner);
            auto modules = passive_plan_->restore(transfer::move(shell), existed,
                                                  state_->references.references,
                                                  transfer::move(history), table.table);
            if (std::holds_alternative<PassiveModuleFault>(modules))
                return fault(DialogueCode::module_state,
                             std::get<PassiveModuleFault>(transfer::move(modules)));
            return RepairedHistory{
                std::get<std::unique_ptr<PassiveCheckpointModules>>(transfer::move(modules)),
                interrupted};
        }
        [[nodiscard]] auto capture_key(std::string_view id) const
            -> std::pair<std::uint64_t, std::uint64_t> {
            auto const* state = state_.get();
            auto table = state->records->identity();
            auto turn = state->records->lookup(id);
            return std::pair{table.outcome ? table.table : 0, turn.outcome ? turn.token.value : 0};
        }
        [[nodiscard]] auto publish_response(Current* turn) -> h::TableLookup {
            auto* table = state_->records.get();
            auto current = turn->projection->current(table, state_->cut.get());
            if (!current)
                return {current, {}};
            return table->stream_response(turn->input.turn, turn->staged, false,
                                          turn->input.timestamp);
        }
        [[nodiscard]] auto publish_result(Current* turn, std::string msg_id,
                                          ir::AuthoredToolResult result, std::string timestamp,
                                          bool commit_delivery,
                                          std::optional<h::ToolSuccessHint> hint)
            -> PublishedResult {
            auto* table = state_->records.get();
            auto prepared = table->prepare_typed_tool_result(
                turn->input.turn, transfer::move(msg_id), transfer::move(result),
                transfer::move(timestamp), bool(commit_delivery), false, transfer::move(hint));
            if (!prepared.outcome)
                return {prepared.outcome, {}};
            auto published = table->publish(prepared.ticket);
            if (!published) {
                auto aborted = table->abort(prepared.ticket);
                if (!aborted)
                    turn->report.cleanup.emplace(history_fault(aborted));
                return {published, {}};
            }
            return {{}, prepared.token, std::exchange(prepared.rollback, {}), prepared.position};
        }
        [[nodiscard]] auto rollback_result(Current* turn, Publication publication)
            -> h::TableLookup {
            auto* table = state_->records.get();
            auto rollback =
                table->prepare_tool_rollback(turn->input.turn, publication.call_id,
                                             std::exchange(publication.rollback, {}), false);
            if (!rollback.outcome) {
                turn->report.cleanup.emplace(history_fault(rollback.outcome));
                return {rollback.outcome, {}};
            }
            auto undone = table->publish(rollback.ticket);
            if (!undone) {
                auto aborted = table->abort(rollback.ticket);
                if (!aborted)
                    turn->report.cleanup.emplace(history_fault(aborted));
                return {undone, {}};
            }
            return {{}, rollback.token};
        }
        [[nodiscard]] auto publish_context(Current* turn) -> h::TableLookup {
            auto* table = state_->records.get();
            std::unique_ptr<p::memory_metadata::Owner> ledger;
            std::vector<std::string> ids;
            for (auto batch = turn->tool_contexts.cbegin(); batch != turn->tool_contexts.cend();
                 ++batch)
                for (auto body = (*batch).cbegin(); body != (*batch).cend(); ++body)
                    if (!body->background_id.empty())
                        ids.push_back(body->background_id);
            if (!ids.empty()) {
                auto before = state_->metadata->read();
                if (before.code != p::memory_metadata::Code::ok)
                    return {{h::TableCode::stale, "background ledger unreadable"}, {}};
                ids.insert(ids.end(), before.background_ids.begin(), before.background_ids.end());
                lease::access::make_rw(ledger).assign(
                    std::make_unique<p::memory_metadata::Owner>());
                auto ready = ledger->replace({before.context_epoch,
                                              transfer::move(ids),
                                              transfer::move(before).receipts,
                                              {}});
                if (ready.code != p::memory_metadata::Code::ok)
                    return {{h::TableCode::schema, "invalid background ledger"}, {}};
            }
            h::ToolContexts input{turn->accepted, turn->tool_contexts};
            auto prepared =
                table->prepare_tool_contexts(turn->input.turn, transfer::move(input), false);
            if (!prepared.outcome)
                return {prepared.outcome, {}};
            auto pushed = table->publish(prepared.ticket);
            if (!pushed) {
                auto aborted = table->abort(prepared.ticket);
                if (!aborted)
                    turn->report.cleanup.emplace(history_fault(aborted));
                return {pushed, {}};
            }
            if (ledger)
                state_->metadata.reset(ledger.release());
            return {{}, prepared.token};
        }
        [[nodiscard]] auto close_record(Current* turn, std::optional<DialogueCloseIntent> intent)
            -> h::TableOutcome {
            auto* table = state_->records.get();
            auto kind = turn->report.cancelled || turn->stop ? h::CloseKind::interrupt
                        : turn->accepted && intent != DialogueCloseIntent::aborted
                            ? h::CloseKind::settle
                            : h::CloseKind::abort;
            h::CloseAction action{kind};
            if (kind != h::CloseKind::settle)
                action.reason.assign(kind == h::CloseKind::interrupt ? "explicit turn interruption"
                                                                     : "native dialogue failure");
            auto prepared =
                table->prepare_record_action(turn->input.turn, transfer::move(action), false);
            if (!prepared.outcome)
                return prepared.outcome;
            if (!prepared.changed)
                return {h::TableCode::invalid, "missing exact dialogue closure"};
            auto published = table->publish(prepared.ticket);
            if (!published) {
                auto aborted = table->abort(prepared.ticket);
                if (!aborted)
                    turn->report.cleanup.emplace(history_fault(aborted));
            }
            if (published && turn->accepted)
                lease::access::make_rw(turn->report.response)
                    .assign(std::exchange(turn->accepted, {}));
            return published;
        }
        [[nodiscard]] auto promote() {
            return promote_closed_prefix(state_.get());
        }
        [[nodiscard]] auto save(MemoryCheckpoint* journal_, std::string stage,
                                PassiveCheckpointCapture captured) {
            return journal_->begin_save(state_.get(), transfer::move(stage),
                                        std::exchange(captured.values, {}), false,
                                        std::exchange(captured.snapshots, {}));
        }
        [[nodiscard]] auto save_round(MemoryCheckpoint* journal_,
                                      PassiveCheckpointCapture captured) {
            return journal_->begin_round_save_queued(state_.get(), "round",
                                                     std::exchange(captured.values, {}), false,
                                                     std::exchange(captured.snapshots, {}));
        }
        [[nodiscard]] auto project(Current* turn,
                                   m::settings::EffortRouteRules const* effort_route_)
            -> pr::ModelProjection::Result {
            if (effort_route_) {
                auto current = state_->cut->read();
                if (current.status != h::Status::ok || !current.stamp)
                    return h::TableOutcome{h::TableCode::stale, "missing generation effort epoch"};
                auto const* r = effort_route_;
                h::GenerationEffort policy{{r->model, r->shape, r->origin, r->endpoints},
                                           current.stamp->incarnation,
                                           current.stamp->generation,
                                           r->levels,
                                           r->updates};
                auto root = state_->records->generation_effort(turn->input.turn, turn->active,
                                                               transfer::move(policy));
                if (!root.outcome)
                    return root.outcome;
                auto level = root.payload ? m::policy::level_index(*root.payload) : std::nullopt;
                if (root.payload && !level)
                    return h::TableOutcome{h::TableCode::schema,
                                           "invalid pinned generation effort"};
                if (level)
                    turn->input.policy.request.level.emplace(*level);
                else
                    turn->input.policy.request.level.reset();
                if (root.payload)
                    turn->root_effort.emplace(transfer::move(root).payload.value());
                else
                    turn->root_effort.reset();
            }
            return pr::ModelProjection::capture(state_->records.get(), state_->cut.get(),
                                                {{"", turn->input.turn, turn->active},
                                                 turn->input.policy,
                                                 turn->input.surface,
                                                 turn->input.limits,
                                                 turn->input.frozen_tools});
        }
        [[nodiscard]] auto bind_count(Current* turn) {
            return turn->projection->bind_count(state_->records.get(), state_->cut.get(),
                                                &turn->count->receipt, turn->input.timeout_ms);
        }
        [[nodiscard]] auto projection_current(Current* turn) {
            return turn->projection->current(state_->records.get(), state_->cut.get());
        }
        [[nodiscard]] auto bind_catalogue(Current* turn, m::HostCataloguePrepared value) {
            return turn->projection->bind_catalogue(state_->records.get(), state_->cut.get(),
                                                    transfer::move(value), turn->input.timeout_ms,
                                                    turn->input.stream);
        }
        [[nodiscard]] auto close_run(std::string_view id, bool cancelled) {
            return state_->cut->close_run(id, cancelled);
        }
        [[nodiscard]] auto epoch() const {
            auto const* state = state_.get();
            return pr::observe_epoch(state->records.get(), state->cut.get());
        }
        [[nodiscard]] auto open_run(CompactCurrent* current) {
            return state_->cut->open_run(current->input.run, &current->source.stamp);
        }
        [[nodiscard]] auto ready_run(std::string_view id, std::string identity) {
            return state_->cut->ready_run(id, transfer::move(identity));
        }
        [[nodiscard]] auto archive(MemoryCheckpoint* journal_, CompactCurrent* current,
                                   std::string identity) const {
            auto const* state = state_.get();
            return journal_->begin_compact_archive(
                state,
                {current->source.stamp, current->source.source_pin, current->source.active_tail},
                current->input.run, transfer::move(identity), current->input.timezone,
                std::exchange(current->source.next_preamble, {}));
        }
        [[nodiscard]] auto install(MemoryCheckpoint* journal_, CompactCurrent* current,
                                   PassiveContributions modules,
                                   std::optional<LogicalRetirementProof> proof,
                                   std::optional<SnapshotCompactProof> snapshots)
            -> MemoryCompactInstall {
            if (auto* text = std::get_if<SemanticCompactCandidate>(&current->candidate))
                return journal_->begin_install_compact_text(
                    state_.get(),
                    {current->source.stamp, current->source.source_pin,
                     current->source.active_tail},
                    current->input.run, text->value.identity, std::exchange(text->document, {}),
                    current->input.timestamp, transfer::move(modules), transfer::move(proof),
                    transfer::move(snapshots));
            if (auto* opaque = std::get_if<CompactOpaqueCandidate>(&current->candidate)) {
                auto identity = opaque->identity;
                return journal_->begin_install_compact_opaque(
                    state_.get(),
                    {current->source.stamp, current->source.source_pin,
                     current->source.active_tail},
                    current->input.run, transfer::move(identity),
                    std::get<CompactOpaqueCandidate>(std::exchange(current->candidate, {})),
                    current->input.timestamp, transfer::move(modules), transfer::move(proof),
                    transfer::move(snapshots));
            }
            return {{MemoryCheckpointCode::unavailable}};
        }
        [[nodiscard]] auto reconcile(MemoryCheckpoint* journal_,
                                     std::optional<p::snapshot_retirement::Plan> cleanup) {
            return journal_->begin_archive_reconcile(state_.get(), transfer::move(cleanup));
        }
        [[nodiscard]] auto acknowledge(std::vector<std::string> ids) {
            return state_->metadata->apply({p::memory_metadata::MutationKind::subtract_background,
                                            {0, transfer::move(ids), {}, {}},
                                            {}});
        }
        [[nodiscard]] auto round_prefix(Current const* turn_) -> ir::ActiveInput {
            auto projected = state_->records->project_active(turn_->input.turn, turn_->active);
            return projected.batch.outcome ? transfer::move(projected).active : ir::ActiveInput{};
        }
        [[nodiscard]] auto effort_pin(m::settings::EffortRouteRules const* r) const {
            auto const* state = state_.get();
            h::EffortRoute route{r->model, r->shape, r->origin, r->endpoints};
            return state->records->latest_effort_pin(lease::access::make_ro(std::as_const(route)));
        }
        [[nodiscard]] auto diagnostic_history() const {
            auto const* state = state_.get();
            return state->records->diagnostic_history();
        }
        [[nodiscard]] auto record_count() const -> std::optional<std::size_t> {
            auto const* state = state_.get();
            auto range = state->records->index_range({0, 0});
            if (!range.outcome)
                return {};
            return range.total;
        }
        [[nodiscard]] auto
        compact_projection(std::optional<std::vector<pr::EpochContribution>> next_authors,
                           bool hot) const {
            auto const* state = state_.get();
            return pr::capture_compact_projection(state->records.get(), state->cut.get(), {}, false,
                                                  transfer::move(next_authors), {}, hot);
        }
        [[nodiscard]] auto logical_cut(std::optional<std::uint64_t> count) const {
            auto const* state = state_.get();
            return state->records->logical_result_cut(count);
        }
        [[nodiscard]] auto reset(MemoryCheckpoint* journal_, std::string operation,
                                 std::string timezone, PassiveContributions contributions,
                                 std::optional<LogicalRetirementProof> proof,
                                 std::optional<SnapshotResetProof> snapshot_proof,
                                 std::optional<p::snapshot_retirement::Plan> cleanup) {
            return journal_->begin_reset(state_.get(), transfer::move(operation),
                                         transfer::move(timezone), transfer::move(contributions),
                                         transfer::move(proof), transfer::move(snapshot_proof),
                                         transfer::move(cleanup));
        }
        [[nodiscard]] auto
        active_projection(std::optional<std::vector<pr::EpochContribution>> next_authors,
                          Current const* turn) {
            return pr::capture_compact_projection(state_->records.get(), state_->cut.get(), {},
                                                  false, transfer::move(next_authors),
                                                  h::TurnKey{turn->input.turn, turn->active.value});
        }
        [[nodiscard]] auto snapshot_cut(std::size_t result_cut) const {
            auto const* state = state_.get();
            return snapshot_compact_cut(state, result_cut);
        }
        [[nodiscard]] auto admit_retirement(std::size_t result_cut,
                                            PassiveRetirementCandidate const* candidate) const {
            if (!candidate)
                return reference_retirement_admission(state_.get(), result_cut);
            return reference_retirement_admission(state_.get(), result_cut, &candidate->proof,
                                                  candidate->snapshots ? &*candidate->snapshots
                                                                       : nullptr);
        }
        [[nodiscard]] auto side_projection(DialogueInput input, ir::ActiveInput prefix) {
            using Side = pr::TransientProjection;
            return Side::capture(
                state_->records.get(), state_->cut.get(), std::exchange(input.epoch, {}),
                std::exchange(input.contributions, {}),
                Side::Question{std::exchange(input.message, {}), std::exchange(input.text, {})},
                std::exchange(input.policy, {}), std::exchange(input.surface, {}), input.limits,
                Side::TurnView{std::exchange(input.frozen_tools, {}), transfer::move(prefix)});
        }
        [[nodiscard]] auto publish_opening(Current* turn,
                                           m::settings::EffortRouteRules const* effort_route_,
                                           std::optional<std::string> const* effort) {
            auto* table = state_->records.get();
            const bool observation = turn->input.source == DialogueSource::observation;
            h::IngressMessage body =
                turn->input.human_body
                    ? h::IngressMessage{h::IngressParts{
                          turn->input.message, std::exchange(turn->input.human_body, {}).value()}}
                : turn->input.observation_capture
                    ? h::IngressMessage{observation_payload(turn->input.message,
                                                            std::exchange(turn->input.text, {}),
                                                            &turn->input.observation_capture)
                                            .dump()}
                    : h::IngressMessage{h::IngressText{
                          turn->input.message, std::exchange(turn->input.text, {}), "{}",
                          observation ? "runtime_context_artifact" : "user_request"}};
            turn->input.human_body.reset();
            // A source timestamp marks a human contribution in the conversation
            // projection. An internal observation has no human author.
            h::OpeningInput opening{
                "{}", transfer::move(body),
                observation ? std::nullopt : std::optional{turn->input.timestamp}, std::string{}};
            if (effort_route_) {
                auto current = state_->cut->read();
                if (current.status != h::Status::ok || !current.stamp || !(*effort))
                    return h::TableContextPrepared{
                        {h::TableCode::stale, "missing opening effort snapshot"}};
                auto const* r = effort_route_;
                std::vector<std::string> sources;
                for (auto pair = r->append_from.cbegin(); pair != r->append_from.cend(); ++pair)
                    if (pair->first == *(*effort))
                        sources.assign(pair->second.begin(), pair->second.end());
                opening.effort.emplace<h::EffortPolicy>(
                    h::EffortPolicy{{r->model, r->shape, r->origin, r->endpoints},
                                    current.stamp->incarnation,
                                    current.stamp->generation,
                                    *(*effort),
                                    r->levels,
                                    transfer::move(sources),
                                    r->updates});
            }
            // Stage the inbox ledger before publishing either side. A restored
            // checkpoint can still owe an ACK for an already-present context.
            std::unique_ptr<p::memory_metadata::Owner> ledger;
            if (!turn->input.handoffs.empty()) {
                auto before = state_->metadata->read();
                if (before.code != p::memory_metadata::Code::ok)
                    return h::TableContextPrepared{
                        {h::TableCode::stale, "background ledger unreadable"}};
                auto ids = std::exchange(before.background_ids, {});
                auto retained = std::ssize(ids);
                for (auto item : transfer::Drain{std::exchange(turn->input.handoffs, {})}) {
                    if (std::binary_search(ids.begin(), ids.begin() + retained, item.id))
                        continue;
                    ids.push_back(item.id);
                    opening.handoffs.push_back(transfer::move(item));
                }
                if (!opening.handoffs.empty()) {
                    lease::access::make_rw(ledger).assign(
                        std::make_unique<p::memory_metadata::Owner>());
                    auto ready = ledger->replace({before.context_epoch,
                                                  transfer::move(ids),
                                                  transfer::move(before).receipts,
                                                  {}});
                    if (ready.code != p::memory_metadata::Code::ok)
                        return h::TableContextPrepared{
                            {h::TableCode::schema, "invalid background ledger"}};
                }
            }
            auto prepared =
                table->prepare_opening(turn->input.turn, transfer::move(opening), false);
            if (prepared.outcome && !prepared.changed)
                lease::access::make_rw(prepared.outcome)
                    .assign(h::TableOutcome{h::TableCode::duplicate,
                                            "dialogue opening already exists"});
            if (prepared.outcome) {
                lease::access::make_rw(prepared.outcome).assign(table->publish(prepared.ticket));
                if (!prepared.outcome) {
                    auto aborted = table->abort(prepared.ticket);
                    if (!aborted)
                        turn->report.cleanup.emplace(history_fault(aborted));
                }
            }
            if (prepared.outcome && ledger)
                state_->metadata.reset(ledger.release());
            return prepared;
        }
        [[nodiscard]] auto publish_epoch(Current* turn, PassivePrompt observed,
                                         personal_semantics::Snapshot const* personal_)
            -> pr::EpochResult {

            if (turn->input.epoch.cold() && personal_)
                personal_semantics::add_author(&turn->input.contributions, &*personal_);
            pr::EpochInput input{turn->input.epoch,
                                 turn->input.turn,
                                 turn->input.boundary,
                                 turn->active,
                                 std::exchange(turn->input.contributions, {}),
                                 turn->input.reminders};
            auto contribution =
                transfer::move(observed).contribute(state_->records.get(), transfer::move(input));
            if (std::holds_alternative<pr::EpochFailure>(contribution))
                return std::get<pr::EpochFailure>(transfer::move(contribution));
            auto value =
                pr::prepare_epoch(state_->records.get(), state_->cut.get(),
                                  std::get<pr::EpochInput>(transfer::move(contribution)), false);
            if (std::holds_alternative<pr::EpochFailure>(value))
                return std::get<pr::EpochFailure>(transfer::move(value));
            auto accepted = std::get<pr::EpochPrepared>(transfer::move(value));
            if (accepted.mutation.changed) {
                if (auto error =
                        pr::validate_epoch(state_->records.get(), state_->cut.get(),
                                           accepted.observed, accepted.turn, accepted.active)) {
                    auto aborted = state_->records->abort(accepted.mutation.ticket);
                    if (!aborted)
                        turn->report.cleanup.emplace(history_fault(aborted));
                    return *error;
                }
                auto published = state_->records->publish(accepted.mutation.ticket);
                if (!published) {
                    auto aborted = state_->records->abort(accepted.mutation.ticket);
                    if (!aborted)
                        turn->report.cleanup.emplace(history_fault(aborted));
                    return pr::EpochFailure{pr::EpochCode::history, published};
                }
            }
            return accepted;
        }
        [[nodiscard]] auto tool_echo(Current const* turn_, std::size_t position,
                                     std::string_view call_id, std::string_view tag,
                                     std::uint64_t round, std::uint64_t activity_id,
                                     std::string_view alias) const {
            auto const* state = state_.get();
            std::optional<channel::ToolEcho> value;
            state->records->visit_tool_result(
                turn_->input.turn, turn_->active, position, call_id,
                [slot = &value, tag, round, activity_id,
                 alias](lease::access::shared_access<ir::ToolResult const> result) {
                    slot->emplace(channel::capture_echo(result, tag, round));
                    if (activity_id)
                        wire_json::replace(
                            &(*slot)->activity,
                            execution::activity_finish(
                                activity_id, alias.empty() ? std::string_view(result->name) : alias,
                                result));
                });
            if (!value)
                return channel::ToolEcho{channel::EchoCode::stale};
            return transfer::move(value).value();
        }
        [[nodiscard]] auto interject(Current* turn_, h::InterjectionAppend input,
                                     std::optional<h::ContextAppend> observation) {
            auto prepared =
                observation ? state_->records->prepare_context(
                                  turn_->input.turn, transfer::move(observation).value(), false)
                            : state_->records->prepare_interjection(turn_->input.turn,
                                                                    transfer::move(input), false);
            if (prepared.outcome && prepared.changed) {
                lease::access::make_rw(prepared.outcome)
                    .assign(state_->records->publish(prepared.ticket));
                if (!prepared.outcome) {
                    auto aborted = state_->records->abort(prepared.ticket);
                    if (!aborted)
                        turn_->report.cleanup.emplace(history_fault(aborted));
                }
            }
            return prepared;
        }
        [[nodiscard]] auto switch_projection(m::HostGenerationPolicyQuery query,
                                             DialogueSwitchRequest value) {
            return pr::capture_switch(state_->records.get(), state_->cut.get(),
                                      {transfer::move(query), std::exchange(value.surface, {}),
                                       value.limits, std::exchange(value.fixed_if_cold, {})});
        }
        [[nodiscard]] auto handoff_source(HandoffCurrent const* handoff) const -> Capture {
            auto const* state = state_.get();
            auto observed = pr::observe_epoch(state->records.get(), state->cut.get());
            if (std::holds_alternative<pr::EpochFailure>(observed))
                return fault(DialogueCode::prompt,
                             std::get<pr::EpochFailure>(transfer::move(observed)));
            auto epoch = std::get<pr::EpochObservation>(transfer::move(observed));
            ir::MessageBatch fixed;
            if (epoch.cold()) {
                if (!handoff->request.fixed_if_cold || !*handoff->request.fixed_if_cold)
                    return fault(DialogueCode::invalid);
                lease::access::make_rw(fixed).assign(*handoff->request.fixed_if_cold);
            } else {
                auto pinned = state->records->preamble_batch(epoch.epoch, epoch.preamble);
                if (!pinned.outcome)
                    return history_fault(pinned.outcome);
                if (!pinned.wire)
                    return fault(DialogueCode::history);
                lease::access::make_rw(fixed).assign(transfer::move(pinned).wire);
            }
            auto source = pr::capture_compact_projection(
                state->records.get(), state->cut.get(),
                epoch.cold() ? std::optional<ir::MessageBatch>{fixed} : std::nullopt, true,
                handoff->options.next_authors);
            if (std::holds_alternative<h::TableOutcome>(source))
                return history_fault(std::get<h::TableOutcome>(transfer::move(source)));
            if (std::holds_alternative<pr::EpochFailure>(source))
                return fault(DialogueCode::prompt,
                             std::get<pr::EpochFailure>(transfer::move(source)));
            return std::pair{std::get<pr::CompactProjection>(transfer::move(source)),
                             transfer::move(fixed)};
        }
        [[nodiscard]] auto reassess(HandoffCurrent const* handoff,
                                    m::HostGenerationPolicyQuery query) -> pr::SwitchProjection {
            auto observed = pr::observe_epoch(state_->records.get(), state_->cut.get());
            if (std::holds_alternative<pr::EpochFailure>(observed))
                return std::get<pr::EpochFailure>(transfer::move(observed));
            auto cold = std::get<pr::EpochObservation>(observed).cold();
            return pr::capture_switch(
                state_->records.get(), state_->cut.get(),
                {transfer::move(query), handoff->request.surface, handoff->request.limits,
                 cold ? std::optional<ir::MessageBatch>{handoff->fixed} : std::nullopt});
        }
    };
    class HistorySlot {
        WorkingHistory live_;

      public:
        lease::access::exclusive_access<WorkingHistory> write;
        explicit HistorySlot(WorkingHistory memory)
            : live_(transfer::move(memory)), write(lease::access::make_rw(live_)) {}
        HistorySlot(HistorySlot const&) = delete;
        HistorySlot(HistorySlot&&) = delete;
        HistorySlot& operator=(HistorySlot const&) = delete;
        HistorySlot& operator=(HistorySlot&&) = delete;
        [[nodiscard]] auto read() const -> decltype(write.borrow_ro()) {
            return write.borrow_ro();
        }
    };
    std::optional<HistorySlot> memory_;
    bool on_owner() const noexcept {
        return owner_.here();
    }
    bool available_ticket() const noexcept {
        return session_ && next_ && next_ < std::numeric_limits<std::uint64_t>::max();
    }
    bool exact(DialogueTicket value) const noexcept {
        return pending_ && pending_->wait.ticket == value;
    }
    bool exact_preparation(DialogueTicket value) const noexcept {
        return turn_ && turn_->ready && turn_->ready->ticket == value &&
               phase_.state() == S::Prepared && !pending_;
    }
    bool exact_completion(DialogueTicket value, S phase) const noexcept {
        return turn_ && turn_->completion && *turn_->completion == value &&
               phase_.state() == phase && !pending_;
    }

    template <E Event, class Ticket>
    std::variant<DialogueWait, DialogueFault> arm(DialogueOperation operation, Ticket ticket,
                                                  int fd) {
        // Only an actual accepted producer operation creates an outer ticket.
        DialogueWait waiting{{session_, next_++, operation}, fd};
        pending_.emplace(Pending{waiting, ticket});
        if (!phase_.dispatch<Event>())
            return fault(DialogueCode::invariant);
        return waiting;
    }
    template <E Event, class Argument>
    std::variant<DialogueWait, DialogueFault> model_operation(DialogueOperation operation,
                                                              Argument value) {
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        auto receipt = model_->begin_native_async(m::ModelAsyncInput(transfer::move(value)));
        if (!receipt.status)
            return fault(DialogueCode::model, receipt.status);
        return arm<Event>(operation, receipt.ticket, receipt.fd);
    }
    template <E Event>
    std::variant<DialogueWait, DialogueFault> storage_operation(DialogueOperation operation,
                                                                MemoryCheckpointAdmission receipt) {
        if (receipt.code != MemoryCheckpointCode::ok)
            return fault(DialogueCode::storage, receipt);
        return arm<Event>(operation, receipt.ticket, receipt.fd);
    }
    DialogueStep finish_terminal(bool healthy) {
        if (pending_ || !turn_)
            return fault(DialogueCode::invariant);
        bool moved = healthy ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Fault>();
        if (!moved)
            return fault(DialogueCode::invariant);
        if (!healthy && turn_->report.persistence)
            terminal_storage_fault_.emplace(*turn_->report.persistence);
        if (turn_->stream)
            turn_->report.outstanding_stream.emplace(*turn_->stream);
        else
            turn_->report.outstanding_stream.reset();
        auto report = std::exchange(turn_->report, {});
        turn_.reset();
        return report;
    }
    DialogueStep report_terminal(bool healthy) {
        if (pending_ || !turn_)
            return fault(DialogueCode::invariant);
        if (!turn_->cache_retirement)
            return finish_terminal(healthy);

        // Every terminal exit consumes the same turn-owned retirement. In
        // particular, cancelling a tool batch needs no live model stream.
        auto retirement = std::exchange(turn_->cache_retirement, {}).value();

        auto operation = healthy ? model_operation<E::RetireCache>(DialogueOperation::retire_cache,
                                                                   transfer::move(retirement))
                                 : model_operation<E::RetireCacheOnFault>(
                                       DialogueOperation::retire_cache, transfer::move(retirement));
        if (std::holds_alternative<DialogueFault>(operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            if (!turn_->report.cleanup)
                turn_->report.cleanup.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return finish_terminal(false);
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep cache_retired(m::CacheRetireResult result) {
        const auto state = phase_.state();
        if (state != S::RetiringCache && state != S::RetiringCacheOnFault)
            return fault(DialogueCode::invariant);
        if (std::holds_alternative<m::Failure>(result)) {
            if (!turn_->report.cleanup)
                turn_->report.cleanup.emplace(
                    model_fault(std::get<m::Failure>(transfer::move(result))));
            return finish_terminal(false);
        }
        return finish_terminal(state == S::RetiringCache);
    }
    template <E Event = E::CloseRecord> DialogueStep request_close() {
        auto* turn = &*turn_;
        if (turn->stream || pending_ || turn->completion)
            return fault(DialogueCode::invariant);
        if (turn->stop)
            turn->report.cancelled = true;
        if (turn->report.cleanup)
            return report_terminal(false);
        if (!turn->record)
            return report_terminal(true);
        lease::access::make_rw(turn->staged).assign({});
        if (!available_ticket()) {
            turn->report.cleanup.emplace(fault(DialogueCode::exhausted));
            return report_terminal(false);
        }
        if (!phase_.dispatch<Event>()) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        DialogueTicket ticket{session_, next_++, DialogueOperation::close_record};
        turn->completion.emplace(ticket);
        return DialogueCloseReady{ticket,
                                  turn->accepted,
                                  {},
                                  turn->report.failure,
                                  turn->report.cleanup,
                                  turn->report.extent,
                                  turn->report.cancelled,
                                  turn->prompt_debug};
    }
    DialogueStep accept_ready(DialogueTicket ticket, bool finalization,
                              std::string fallback_reply) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::Draft))
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        turn->completion.reset();
        if (turn->stop || turn->report.cancelled || turn->report.failure || turn->report.cleanup) {
            lease::access::make_rw(turn->staged).assign({});
            return request_close();
        }
        if (!turn->staged || !turn->projection || !turn->report.joined || turn->stream) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return request_close();
        }
        // Do not publish an answer or batch if the owner cannot issue its exact
        // subsequent completion receipt.
        if (!available_ticket() || next_ >= std::numeric_limits<std::uint64_t>::max() - 1) {
            turn->report.cleanup.emplace(fault(DialogueCode::exhausted));
            return request_close();
        }
        turn->finalization_only |= finalization;
        auto calls = turn->input.tools_enabled ? extract_tool_calls(turn->staged)
                                               : std::optional<std::vector<ir::ToolCallLocator>>(
                                                     std::vector<ir::ToolCallLocator>{});
        if (!calls) {
            turn->report.failure.emplace(fault(DialogueCode::unsupported_response));
            lease::access::make_rw(turn->staged).assign({});
            return request_close();
        }
        const bool has_calls = !calls->empty();
        if (turn->finalization_only && (has_calls || !text_only(turn->staged, false))) {
            // Finalization revokes tool authority without altering the prompt-cache
            // wire surface. Replace unexecuted calls or empty output with fallback text.
            auto text = fallback_reply.empty() ? std::string(default_finalization_fallback)
                                               : transfer::move(fallback_reply);
            lease::access::make_rw(turn->staged)
                .assign(make_fallback_answer(turn->round_response_id(), transfer::move(text)));
            calls->clear();
        }
        auto published = memory_->write->publish_response(turn);
        if (!published.outcome) {
            turn->report.failure.emplace(history_fault(published.outcome));
            lease::access::make_rw(turn->staged).assign({});
            return request_close();
        }
        turn->active.value = published.token.value;
        lease::access::make_rw(turn->accepted).assign(std::exchange(turn->staged, {}));
        turn->report.history_accepted = true;
        if (!calls->empty()) {
            if (!phase_.dispatch<E::AcceptBatch>()) {
                turn->report.cleanup.emplace(fault(DialogueCode::invariant));
                return report_terminal(false);
            }
            turn->batch_round = true;
            lease::access::make_rw(turn->expected_calls).assign(transfer::move(calls).value());
            turn->recorded_calls = 0;
            turn->batch_id = next_++;
            DialogueTicket next_ticket{session_, next_++, DialogueOperation::record_tool};
            turn->completion.emplace(next_ticket);
            return DialogueAcceptedBatch{next_ticket, turn->batch_id, turn->accepted,
                                         turn->expected_calls, turn->prompt_debug};
        }
        turn->batch_round = false;
        return request_close<E::AcceptDraft>();
    }
    std::optional<Publication> publication_;
    std::optional<DialogueFault> publish_tool_ready(DialogueTicket ticket, std::string call_id,
                                                    ir::AuthoredToolResult result,
                                                    std::string timestamp, bool commit_delivery,
                                                    std::optional<h::ToolSuccessHint> hint,
                                                    std::vector<h::ToolContextBody> contexts) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::ToolBatch))
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        if (!turn->batch_round || turn->recorded_calls >= turn->expected_calls.size() ||
            turn->expected_calls[turn->recorded_calls].call_id != call_id ||
            result.value.call_id != call_id || !ir::valid_utf8(timestamp))
            return fault(DialogueCode::invalid);
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        if (turn->tool_contexts.size() != turn->expected_calls.size())
            turn->tool_contexts.resize(turn->expected_calls.size());
        lease::access::make_rw(turn->tool_contexts[turn->recorded_calls])
            .assign(transfer::move(contexts));
        // The batch's last result takes the context with it: one write, the result first, then what the tools declared.
        const bool last_of_batch = turn->recorded_calls + 1 == turn->expected_calls.size();
        const bool declared =
            last_of_batch && read_range::any(turn->tool_contexts.begin(), turn->tool_contexts.end(),
                                             [](auto const* group) { return !group->empty(); });
        auto msg_id = turn->input.turn + "-tool-" + std::to_string(turn->round) + "-" +
                      std::to_string(turn->recorded_calls) + "-" + call_id;
        auto captures = result.value.snapshot_refs;
        if (!captures.empty() && !commit_delivery)
            return fault(DialogueCode::reference_owner);
        auto outcome = memory_->write->publish_result(
            turn, transfer::move(msg_id), transfer::move(result), transfer::move(timestamp),
            commit_delivery, transfer::move(hint));
        if (!outcome.outcome)
            return history_fault(outcome.outcome);
        turn->active.value = outcome.token.value;
        turn->completion.reset();
        publication_.emplace(Publication{ticket, transfer::move(call_id),
                                         std::exchange(outcome.rollback, {}),
                                         transfer::move(captures), declared, outcome.position});
        return {};
    }
    DialogueStep finish_tool_ready(DialogueTicket ticket, bool committed) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!publication_ || publication_->ticket != ticket || !turn_ ||
            phase_.state() != S::ToolBatch)
            return fault(DialogueCode::stale);
        auto publication = std::exchange(publication_, {}).value();

        auto* turn = &*turn_;
        turn->completion.emplace(ticket);
        if (!committed) {
            auto undone = memory_->write->rollback_result(turn, transfer::move(publication));
            if (undone.outcome)
                turn->active.value = undone.token.value;
            else if (!turn->report.cleanup)
                turn->report.cleanup.emplace(history_fault(undone.outcome));
            return fault(DialogueCode::storage);
        }
        for (auto ref : transfer::Drain{std::exchange(publication.captures, {})})
            turn->captures.push_back(transfer::move(ref));
        const bool declared = publication.declared;
        if (declared) {
            // The context is a publication of its own. The table takes it once the batch's record is coherent
            // again, after the result's write: not beside a result, under a draft.
            auto context = memory_->write->publish_context(turn);
            if (!context.outcome)
                return history_fault(context.outcome);
            turn->active.value = context.token.value;
        }
        turn->completion.reset();
        ++turn->recorded_calls;
        if (!phase_.dispatch<E::RecordTool>()) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        DialogueTicket next_ticket{session_, next_++, DialogueOperation::record_tool};
        turn->completion.emplace(next_ticket);
        return DialogueToolRecorded{next_ticket, turn->expected_calls.size() - turn->recorded_calls,
                                    publication.position};
    }
    DialogueStep abort_batch_ready(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::ToolBatch))
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        turn->completion.reset();
        turn->batch_round = false;
        turn->stop = true;
        return request_close();
    }
    DialogueStep settle_ready(DialogueTicket ticket, std::optional<DialogueCloseIntent> intent) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::ClosingRecord) &&
            !exact_completion(ticket, S::RoundSettled) && !exact_completion(ticket, S::RoundQueued))
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        turn->completion.reset();
        if (intent == DialogueCloseIntent::interrupted)
            turn->report.cancelled = true;
        auto closure = memory_->write->close_record(turn, intent);
        if (!closure) {
            if (!turn->report.cleanup)
                turn->report.cleanup.emplace(history_fault(closure));
            if (!turn->report.failure)
                turn->report.failure.emplace(history_fault(closure));
            return report_terminal(false);
        }
        turn->report.memory_closed = true;
        auto promoted = memory_->write->promote();
        if (!promoted.history || promoted.cut != h::Status::ok) {
            turn->report.persistence.emplace(
                fault(DialogueCode::history, transfer::move(promoted)));
            return report_terminal(false);
        }
        if (!available_ticket()) {
            turn->report.persistence.emplace(fault(DialogueCode::exhausted));
            return report_terminal(false);
        }
        auto modules = capture_checkpoint_modules();
        if (std::holds_alternative<DialogueFault>(modules)) {
            turn->report.persistence.emplace(std::get<DialogueFault>(transfer::move(modules)));
            return report_terminal(false);
        }
        auto captured = std::get<PassiveCheckpointCapture>(transfer::move(modules));
        auto receipt =
            memory_->write->save(journal_.get(), "resident_checkpoint", transfer::move(captured));
        auto operation = storage_operation<E::Save>(DialogueOperation::save, receipt);
        if (std::holds_alternative<DialogueFault>(operation)) {
            turn->report.persistence.emplace(std::get<DialogueFault>(transfer::move(operation)));
            if (pending_)
                return fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    void log_model_failure(std::string_view stage, m::Failure const* failed,
                           m::budget::CountSettlement const* fallback) const {
        ir::Json event = {{"event", fallback ? "count_probe_failed" : "model_operation_failed"},
                          {"diagnostic_only", true},
                          {"stage", stage},
                          {"model_kind", static_cast<int>(failed->kind)},
                          {"model_extent", static_cast<int>(failed->extent)}};
        if (failed->http_status)
            wire_json::put(&event, "http_status", *failed->http_status);
        // Only local converter refusals have a public diagnostic contract. Never
        // serialize provider detail, transport errors, request data or headers.
        if (failed->extent == m::Extent::not_submitted &&
            (failed->kind == m::FailureKind::unsupported ||
             failed->kind == m::FailureKind::invalid_request) &&
            !failed->diagnostic.empty() && failed->diagnostic.size() <= 512 &&
            ir::valid_utf8(failed->diagnostic))
            wire_json::put(&event, "diagnostic", failed->diagnostic);
        if (turn_) {
            auto const* turn = &*turn_;
            wire_json::put(&event, "turn_token", turn->active.value);
            wire_json::put(&event, "round_index", turn->round);
            wire_json::put(&event, "catalogue_generation", turn->input.policy.generation);
            auto const* endpoint = &turn->input.policy.endpoint;
            if (endpoint->size() <= 128 && valid_identity(*endpoint))
                wire_json::put(&event, "endpoint", *endpoint);
            if (turn->budget_facts) {
                auto const* facts = &*turn->budget_facts;
                using Action = m::budget::CountAction;
                wire_json::put(&event, "count_action",
                               facts->action == Action::required ? "required"
                               : facts->action == Action::probe  ? "probe"
                                                                 : "local");
                wire_json::put(&event, "estimate", facts->estimate);
                wire_json::put(&event, "growth", facts->growth);
                wire_json::put(&event, "target", facts->target);
                wire_json::put(&event, "baseline_matched", facts->matched);
                wire_json::put(&event, "uncertain", facts->uncertain);
                wire_json::put(&event, "native_window", facts->native_window);
            }
        }
        if (stage == "count" || stage == "count_join")
            wire_json::put(&event, "generation_extent", static_cast<int>(m::Extent::not_submitted));
        else if (stage == "generate_open")
            wire_json::put(&event, "generation_extent", static_cast<int>(failed->extent));
        if (fallback) {
            wire_json::put(&event, "conservative_estimate", fallback->input_tokens);
            wire_json::put(&event, "target", fallback->target);
            wire_json::put(&event, "compact_required", fallback->admission->compact_required);
        }
        stdio::line(stderr, {"pal-diag ", event.dump().c_str()});
    }
    void log_model_failure(std::string_view stage, m::Failure const* failed) const {
        return log_model_failure(stage, failed, nullptr);
    }

    DialogueStep fail_before_stream(DialogueFault error, std::string_view stage) {
        if (auto* failure = std::get_if<m::Failure>(&error.evidence))
            log_model_failure(stage, &*failure);
        else if (auto* receipt = std::get_if<m::HostCataloguePrepared>(&error.evidence);
                 receipt && receipt->failure)
            log_model_failure(stage, &*receipt->failure);
        turn_->report.failure.emplace(transfer::move(error));
        return request_close();
    }
    DialogueStep fail_before_stream(DialogueFault error) {
        return fail_before_stream(transfer::move(error), "prepare");
    }

    DialogueStep schedule_measure() {
        auto* turn = &*turn_;
        turn->budget_facts.reset();
        auto projection = memory_->write->project(
            turn, settings_bound_ && effort_route_ ? &*effort_route_ : nullptr);
        if (std::holds_alternative<h::TableOutcome>(projection))
            return fail_before_stream(
                history_fault(std::get<h::TableOutcome>(transfer::move(projection))));
        turn->projection.emplace(std::get<pr::ModelProjection>(transfer::move(projection)));
        turn->clarified = false;
        auto preparation = turn->projection->preparation();
        preparation.require_active_route = settings_bound_;
        // Diagnostic recipes remain local-only. The common resident consumes
        // the selected model owner's actual count plan before generation.
        preparation.budget.limits.verify = turn->input.automatic_compact;
        auto operation =
            model_operation<E::Measure>(DialogueOperation::prepare, transfer::move(preparation));
        if (std::holds_alternative<DialogueFault>(operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return fail_before_stream(std::get<DialogueFault>(transfer::move(operation)));
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep observe(std::optional<m::TextDelta> delta) {
        auto* turn = &*turn_;
        auto operation = model_operation<E::Observe>(
            DialogueOperation::observe, m::AsyncObserve{*turn->stream, turn->input.stream});
        if (std::holds_alternative<DialogueFault>(operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            turn->report.failure.emplace(std::get<DialogueFault>(transfer::move(operation)));
            // Opening has already produced a live stream. Join directly;
            // never invent an observation admission that did not happen.
            return join_stream();
        }
        auto wait = std::get<DialogueWait>(transfer::move(operation));
        if (!turn->stop && delta)
            wait.delta.emplace(transfer::move(delta).value());
        return wait;
    }
    DialogueStep join_stream() {
        auto* turn = &*turn_;
        auto operation = model_operation<E::Join>(
            DialogueOperation::join,
            m::AsyncHumanClose{*turn->stream,
                               turn->prompt_debug,
                               turn->prompt_debug ? turn->staged : ir::ResponseRef{},
                               turn->report.extent,
                               turn->prompt_debug ? turn->round_response_id() : std::string{},
                               {},
                               !turn->stop && !turn->report.failure && bool(turn->staged)});
        if (std::holds_alternative<DialogueFault>(operation)) {
            turn->report.cleanup.emplace(std::get<DialogueFault>(transfer::move(operation)));
            if (pending_)
                return fault(DialogueCode::invariant);
            // Keep physical stream evidence with the host, and do not publish
            // or persist a purportedly finished turn.
            return report_terminal(false);
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep count_complete(Current::CountOutcome outcome) {
        auto* turn = &*turn_;
        if (!turn->count || turn->stream) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        auto receipt = std::exchange(turn->count->receipt, {});
        turn->count.reset();
        if (!phase_.dispatch<E::CountSettled>()) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        if (turn->stop) {
            turn->report.cancelled = true;
            return request_close();
        }
        if (turn->clarified)
            return schedule_measure();
        if (std::holds_alternative<DialogueFault>(outcome))
            return fail_before_stream(std::get<DialogueFault>(transfer::move(outcome)), "count");
        auto settled = std::get<m::budget::CountSettlement>(transfer::move(outcome));
        auto* count = &receipt.prepared->budget.count;
        auto* policy = &count->plan.policy;
        // Only a settled optional probe can carry a conservative admission.
        // An unmeasured required count never grants generation authority.
        if (settled.count_failure &&
            (policy->count != m::budget::CountAction::probe || !policy->terms ||
             policy->terms->required || settled.count_failure->kind == m::FailureKind::closed ||
             !settled.admission || settled.estimate_high))
            return fail_before_stream(model_fault(transfer::move(settled).count_failure.value()),
                                      "count");
        if (!policy->terms || !settled.admission ||
            settled.admission->basis != policy->terms->admission || settled.estimate_high ||
            settled.admission->compact_required !=
                bool(settled.target && settled.input_tokens > settled.target))
            return fail_before_stream(fault(DialogueCode::invariant));
        if (settled.count_failure)
            log_model_failure("count", &*settled.count_failure, &settled);
        policy->count = m::budget::CountAction::local;
        policy->target = settled.target;
        policy->premium = settled.premium;
        policy->admission.emplace(*settled.admission);
        policy->terms.reset();
        count->seed.reset();
        count->plan.measured.estimate = settled.input_tokens;
        count->plan.measured.uncertain = false;
        return prepared(transfer::move(receipt));
    }
    DialogueStep count_join() {
        auto* turn = &*turn_;
        auto operation = model_operation<E::JoinCount>(DialogueOperation::count_join,
                                                       m::AsyncClose{*turn->stream});
        if (std::holds_alternative<DialogueFault>(operation)) {
            turn->report.cleanup.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return report_terminal(false);
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep count_observe() {
        auto* turn = &*turn_;
        auto operation = model_operation<E::ObserveCount>(DialogueOperation::count_observe,
                                                          m::AsyncObserve{*turn->stream});
        if (std::holds_alternative<DialogueFault>(operation)) {
            turn->count->outcome.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return count_join();
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep count_opened(m::HostBudgetOpening value) {
        auto* turn = &*turn_;
        if (!turn->count || turn->stream) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        if (auto* opened = std::get_if<m::HostOpened>(&value)) {
            turn->stream.emplace(opened->id);
            return count_observe();
        }
        if (std::holds_alternative<m::budget::CountSettlement>(value))
            return count_complete(std::get<m::budget::CountSettlement>(transfer::move(value)));
        if (std::holds_alternative<m::Failure>(value))
            return count_complete(model_fault(std::get<m::Failure>(transfer::move(value))));
        if (std::holds_alternative<m::MountReply>(value))
            return count_complete(
                fault(DialogueCode::model, std::get<m::MountReply>(transfer::move(value))));
        return count_complete(fault(DialogueCode::invariant));
    }
    DialogueStep count_observed(m::Observed value) {
        auto* turn = &*turn_;
        if (!turn->count || !turn->stream) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        if (std::holds_alternative<m::budget::CountSettlement>(value))
            turn->count->outcome.emplace(
                std::get<m::budget::CountSettlement>(transfer::move(value)));
        else if (auto* observed = std::get_if<m::HostObservation>(&value)) {
            if (std::holds_alternative<m::Activity>(observed->value))
                return count_observe();
            if (std::holds_alternative<m::Failure>(observed->value))
                turn->count->outcome.emplace(model_fault(std::get<m::Failure>(
                    std::get<m::HostObservation>(transfer::move(value)).value)));
            else if (std::holds_alternative<m::Cancelled>(observed->value))
                turn->count->outcome.emplace(model_fault(m::host_failure(
                    m::FailureKind::closed, m::Extent::unknown, "native budget count cancelled")));
            else
                turn->count->outcome.emplace(fault(DialogueCode::unsupported_response));
        } else
            turn->count->outcome.emplace(fault(DialogueCode::unsupported_response));
        return count_join();
    }
    DialogueStep count_joined(m::CloseResult value) {
        auto* turn = &*turn_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            log_model_failure("count_join", &*error);
            turn->report.cleanup.emplace(model_fault(std::get<m::Failure>(transfer::move(value))));
            return report_terminal(false);
        }
        turn->stream.reset();
        if (!turn->count || !turn->count->outcome) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        return count_complete(std::exchange(turn->count->outcome, {}).value());
    }
    DialogueStep prepared(m::HostCataloguePrepared value) {
        auto* turn = &*turn_;
        if (turn->report.cleanup)
            return report_terminal(false);
        if (turn->stop) {
            turn->report.cancelled = true;
            return request_close();
        }
        if (turn->clarified) {
            // The old read-only result was actually consumed. The new explicit
            // user input has changed R; no provider generation was submitted.
            return schedule_measure();
        }
        if (value.prepared && !turn->budget_facts) {
            auto const* plan = &value.prepared->budget.count.plan;
            auto const* measured = &plan->measured;
            turn->budget_facts.emplace(Current::BudgetFacts{
                plan->policy.count, measured->estimate, measured->growth, plan->policy.target,
                measured->matched, measured->uncertain, measured->native_window});
        }
        if (turn->input.automatic_compact && value.admission.code == m::HostCatalogCode::ok &&
            value.admission.storage && value.admission.replay_pin &&
            value.admission.result.decision.code == m::policy::Code::ok && !value.failure &&
            value.prepared) {
            auto const* plan = &value.prepared->budget.count.plan;
            if (plan->measured && plan->policy.count != m::budget::CountAction::local) {
                turn->count.emplace(Current::PendingCount{transfer::move(value), {}});
                auto input = memory_->write->bind_count(turn);
                if (!input)
                    return fail_before_stream(
                        fault(DialogueCode::model, std::exchange(turn->count, {}).value().receipt));
                auto operation = model_operation<E::OpenCount>(DialogueOperation::count_open,
                                                               transfer::move(input).value());
                if (std::holds_alternative<DialogueFault>(operation)) {
                    turn->count.reset();
                    return fail_before_stream(std::get<DialogueFault>(transfer::move(operation)));
                }
                return std::get<DialogueWait>(transfer::move(operation));
            }
            // Reserve the unconsumed mailbox prefix against the settled budget.
            // This is only a fence decision. Published input gets a fresh admission.
            const bool pending_overflow =
                plan->policy.target && turn->pending_input_tokens &&
                (plan->measured.estimate >= plan->policy.target ||
                 turn->pending_input_tokens > plan->policy.target - plan->measured.estimate);
            if (plan->measured && plan->policy.count == m::budget::CountAction::local &&
                plan->policy.admission &&
                (plan->policy.admission->compact_required || pending_overflow ||
                 turn->manual_compact)) {
                if (journal_->round_queue_active()) {
                    if (!available_ticket())
                        return fail_before_stream(fault(DialogueCode::exhausted));
                    turn->pending_prepared.emplace(transfer::move(value));
                    auto receipt = journal_->begin_round_flush();
                    auto operation =
                        storage_operation<E::DrainRounds>(DialogueOperation::round_flush, receipt);
                    if (std::holds_alternative<DialogueFault>(operation)) {
                        turn->pending_prepared.reset();
                        return fail_before_stream(
                            std::get<DialogueFault>(transfer::move(operation)));
                    }
                    return std::get<DialogueWait>(transfer::move(operation));
                }
                auto current = memory_->write->projection_current(turn);
                if (!current)
                    return fail_before_stream(history_fault(current));
                if (!available_ticket() || !phase_.dispatch<E::BudgetCompact>())
                    return fail_before_stream(fault(DialogueCode::exhausted));
                turn->optional_compact = turn->manual_compact &&
                                         !plan->policy.admission->compact_required &&
                                         !pending_overflow;
                DialogueTicket ticket{session_, next_++, DialogueOperation::auto_compact};
                turn->completion.emplace(ticket);
                return DialogueNeedsCompact{ticket, plan->policy.admission->basis.generation_target,
                                            plan->policy.admission->basis.reserved_output};
            }
        }
        auto bound = memory_->write->bind_catalogue(turn, transfer::move(value));
        if (std::holds_alternative<h::TableOutcome>(bound))
            return fail_before_stream(
                history_fault(std::get<h::TableOutcome>(transfer::move(bound))));
        if (std::holds_alternative<m::Failure>(bound))
            return fail_before_stream(model_fault(std::get<m::Failure>(transfer::move(bound))));
        if (std::holds_alternative<m::HostCataloguePrepared>(bound))
            return fail_before_stream(fault(
                DialogueCode::model, std::get<m::HostCataloguePrepared>(transfer::move(bound))));
        if (!available_ticket())
            return fail_before_stream(fault(DialogueCode::exhausted));
        if (!phase_.dispatch<E::Prepared>())
            return fail_before_stream(fault(DialogueCode::invariant));
        DialogueTicket ticket{session_, next_++, DialogueOperation::submit_generation};
        turn->ready.emplace(Current::ReadyGeneration{
            ticket, std::get<m::BoundGenerateOpening>(transfer::move(bound))});
        return DialoguePrepared{ticket};
    }
    DialogueStep submit_ready(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_preparation(ticket))
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        auto ready = std::exchange(turn->ready, {}).value();

        if (turn->report.cleanup)
            return report_terminal(false);
        if (turn->stop) {
            turn->report.cancelled = true;
            return request_close();
        }
        // An explicit clarification can arrive after measurement but before
        // submission. Consume the old receipt and remeasure the new R only;
        // do not reuse its old bound opening or submit a generation.
        if (turn->clarified)
            return schedule_measure();
        if (!turn->projection)
            return fail_before_stream(fault(DialogueCode::invariant));
        auto current = memory_->write->projection_current(turn);
        if (!current)
            return fail_before_stream(history_fault(current));
        auto operation = model_operation<E::Open>(
            DialogueOperation::open,
            m::BoundHumanGenerate{
                {transfer::move(ready).opening, turn->round_response_id(), turn->input.stream},
                m::HumanGenerateKind::ordinary,
                turn->prompt_debug,
                turn->input.transient ? std::string{} : turn->input.turn,
                turn->input.transient ? std::string{} : turn->sealed_round_through});
        if (std::holds_alternative<DialogueFault>(operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return fail_before_stream(std::get<DialogueFault>(transfer::move(operation)));
        }
        // Submission is not inferred from an admitted FF operation.
        turn->report.extent = m::Extent::unknown;
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep opened(m::HostGenerateResult value) {
        auto* turn = &*turn_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            turn->report.extent = error->extent;
            return fail_before_stream(model_fault(std::get<m::Failure>(transfer::move(value))),
                                      "generate_open");
        }
        if (std::holds_alternative<m::MountReply>(value)) {
            turn->report.extent = m::Extent::not_submitted;
            return fail_before_stream(
                fault(DialogueCode::model, std::get<m::MountReply>(transfer::move(value))));
        }
        auto accepted = std::get<m::HostOpened>(transfer::move(value));
        if (!m::prompt_debug_failed(turn->report.debug_failure))
            turn->report.debug_failure = accepted.debug_failure;
        turn->stream.emplace(accepted.id);
        if (accepted.cache_ownership == m::HostCacheOwnership::dialogue_turn &&
            !turn->cache_retirement)
            turn->cache_retirement.emplace(m::RetireCacheTurn{turn->input.turn});
        observe_cache(m::cache_status::opened(transfer::move(accepted).evidence));
        return observe({});
    }
    DialogueStep observed(m::Observed value) {
        auto* turn = &*turn_;
        if (auto* observed = std::get_if<m::HostObservation>(&value))
            if (auto* failed = std::get_if<m::Failure>(&observed->value))
                log_model_failure("generate_observe", &*failed);
        auto wave = reduce_text_observation(&turn->report, &turn->staged, transfer::move(value),
                                            turn->input.tools_enabled, false);
        return wave.more ? observe(transfer::move(wave).delta) : join_stream();
    }
    template <class Report> void observe_accounting(Report* report, m::usage::Reply value) {
        auto code = usage_observed_.accept(transfer::move(value));
        if (code == m::usage::Code::ok)
            return;
        report->accounting_failure.emplace(code);
        if (!report->failure)
            report->failure.emplace(fault(DialogueCode::usage, code));
    }

    DialogueStep joined(m::HumanCloseReceipt value) {
        auto* turn = &*turn_;
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(turn->report.debug_failure))
            turn->report.debug_failure = value.debug_failure;
        if (auto* failure = std::get_if<m::Failure>(&value.physical)) {
            log_model_failure("generate_join", &*failure);
            turn->report.cleanup.emplace(
                model_fault(std::get<m::Failure>(transfer::move(value).physical)));
            return report_terminal(false);
        }
        turn->report.joined.emplace(std::get<m::Joined>(std::exchange(value.physical, {})));
        turn->stream.reset();
        observe_accounting(&turn->report, transfer::move(value).accounting);
        if (turn->stop)
            turn->report.cancelled = true;
        if (turn->report.failure || turn->report.cancelled || !turn->staged)
            return request_close();
        if (!available_ticket()) {
            turn->report.cleanup.emplace(fault(DialogueCode::exhausted));
            return report_terminal(false);
        }
        if (!phase_.dispatch<E::DraftReady>()) {
            turn->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        DialogueTicket ticket{session_, next_++, DialogueOperation::accept_draft};
        turn->completion.emplace(ticket);
        return DialogueDraft{ticket};
    }
    // Compact has its own explicit human admission and one live producer
    // credit. No model observation can select this entry, change route,
    // invoke a tool, or initiate another generation.
    void load_personal_if_ready() {
        if (!personal_ && personal_store_ && personal_store_->ensure_open()) {
            if (auto profile = personal_store_->read())
                personal_.emplace(transfer::move(profile).value());
        }
    }
    bool reconcile_pending_personal() {
        if (!pending_personal_ || !personal_store_)
            return true;
        if (!personal_store_->resolve(pending_personal_->epoch, pending_personal_->durable))
            return false;
        pending_personal_.reset();
        if (auto current = personal_store_->read())
            personal_.emplace(*transfer::move(current));
        return true;
    }
    bool clear_personal_semantics() {
        if (!personal_store_) {
            pending_personal_.reset();
            personal_.emplace(personal_semantics::Snapshot{});
            return true;
        }
        if (!personal_store_->clear())
            return false;
        pending_personal_.reset();
        personal_.emplace(personal_semantics::Snapshot{});
        return true;
    }
    void restore_personal(ColdMemory const* memory) {
        if (!personal_store_ || !personal_store_->ensure_open())
            return;
        if (auto pending = personal_store_->pending()) {
            bool durable = false;
            auto observed = pr::observe_epoch(memory->records.get(), memory->cut.get());
            if (auto* epoch = std::get_if<pr::EpochObservation>(&observed)) {
                if (!epoch->cold() && epoch->epoch == pending->epoch) {
                    auto pinned = memory->records->preamble_batch(epoch->epoch, epoch->preamble);
                    if (!pinned.outcome)
                        return; // Do not discard a pending row without an exact read.
                    durable = personal_semantics::matches(pinned.messages, pending->proposal.text);
                }
                if (!personal_store_->resolve(pending->epoch, durable)) {
                    pending_personal_.emplace(
                        personal_semantics::PendingSettlement{pending->epoch, durable});
                    if (durable)
                        personal_.emplace(personal_semantics::Snapshot{pending->proposal.base + 1,
                                                                       pending->proposal.text});
                    std::fputs("personal semantics pending reconciliation deferred\n", stderr);
                    return;
                }
            }
        }
        pending_personal_.reset();
        if (auto profile = personal_store_->read())
            personal_.emplace(transfer::move(profile).value());
        else
            personal_.reset();
    }
    void stage_personal(CompactCurrent* current) {
        load_personal_if_ready();
        if (!personal_store_ || !personal_ || !current->source.next_preamble ||
            !current->input.next_authors)
            return;
        auto rebuild = [current](personal_semantics::Snapshot const* snapshot)
            -> std::optional<h::FixedPreambleCommit> {
            if (snapshot->text.empty())
                return current->source.next_preamble;
            auto authors = *current->input.next_authors;
            personal_semantics::add_author(&authors, snapshot);
            auto prepared =
                pr::prepare_fixed_successor(current->source.stamp, transfer::move(authors));
            if (std::holds_alternative<h::FixedPreambleCommit>(prepared))
                return std::get<h::FixedPreambleCommit>(transfer::move(prepared));
            return {};
        };
        if (auto* semantic = std::get_if<SemanticCompactCandidate>(&current->candidate);
            semantic && semantic->personal && semantic->personal->base == personal_->revision &&
            personal_->revision < std::numeric_limits<std::int64_t>::max() &&
            reconcile_pending_personal()) {
            personal_semantics::Snapshot snapshot{personal_->revision + 1,
                                                  semantic->personal->text};
            if (auto proposed = rebuild(&snapshot);
                proposed && personal_store_->stage(&*semantic->personal, proposed->epoch)) {
                current->personal_epoch.emplace(proposed->epoch);
                current->source.next_preamble.emplace(*transfer::move(proposed));
                return;
            }
            std::fputs("personal semantics update not staged\n", stderr);
        }
        // Native/opaque Compact (or an un-staged update) only carries the existing
        // snapshot through the same canonical fixed-preamble compiler.
        if (!personal_->text.empty()) {
            if (auto carried = rebuild(&*personal_))
                current->source.next_preamble.emplace(*transfer::move(carried));
            else
                std::fputs("personal semantics preamble unavailable\n", stderr);
        }
    }
    DialogueStep finish_compact(bool healthy, std::optional<DialogueFault> error) {
        auto* current = &*compact_;
        auto* report = &current->report;
        if (pending_)
            return fault(DialogueCode::invariant);
        if (error)
            report->failure.emplace(transfer::move(error).value());
        if (current->stream || current->opaque_attempt)
            healthy = false;
        if (current->stream)
            report->outstanding_stream.emplace(*current->stream);
        else
            report->outstanding_stream.reset();
        if (current->opaque_attempt)
            report->outstanding_attempt.emplace(*current->opaque_attempt);
        else
            report->outstanding_attempt.reset();
        if (current->run_open) {
            // A partially published table must be fenced, not converted into
            // an ordinary failed run. The persisted checkpoint stays authoritative.
            if (report->install && report->install->history_published)
                healthy = false;
            else {
                auto status = memory_->write->close_run(current->input.run, report->cancelled);
                report->run_closure.emplace(status);
                if (status != h::Status::ok)
                    healthy = false;
                current->run_open = false;
            }
        }
        if (current->personal_epoch && !(report->install && report->install->history_published) &&
            !report->installed) {
            if (!personal_store_->resolve(*current->personal_epoch, false)) {
                pending_personal_.emplace(
                    personal_semantics::PendingSettlement{*current->personal_epoch, false});
                std::fputs("personal semantics staging cleanup deferred\n", stderr);
            }
        }
        report->ready = healthy && !report->cleanup;
        // A candidate becomes a separate owner-side proposal only after
        // the exact Compact installation, checkpoint and archive receipt.
        if (report->ready && report->installed && report->checkpoint &&
            report->checkpoint->transport.ok() && report->checkpoint->reply.failure.ok() &&
            report->reconciliation && archive_complete(&*report->reconciliation) &&
            !report->failure && !report->candidate_failure && !report->cancelled) {
            if (auto* text = std::get_if<SemanticCompactCandidate>(&current->candidate)) {
                report->proposal_diagnostics = text->value.proposal_diagnostics;
                if (text->value.proposal) {
                    text->value.proposal->batch.assign("compact_" + current->input.run);
                    report->proposal.emplace(std::exchange(text->value.proposal, {}).value());
                }
            }
        }
        if (handoff_) {
            const bool complete =
                report->ready && report->installed && report->checkpoint &&
                report->checkpoint->transport.ok() && report->checkpoint->reply.failure.ok() &&
                report->reconciliation && archive_complete(&*report->reconciliation) &&
                !report->failure && !report->candidate_failure && !report->cancelled;
            handoff_->report.compact.emplace(std::exchange(compact_, {}).value().report);

            if (complete)
                return reassess_handoff();
            return finish_handoff(healthy && handoff_->report.compact->ready,
                                  fault(DialogueCode::history));
        }
        if (turn_ && current->source.active_tail) {
            const bool installed =
                report->ready && report->installed && report->checkpoint &&
                report->checkpoint->transport.ok() && report->checkpoint->reply.failure.ok() &&
                report->reconciliation && archive_complete(&*report->reconciliation) &&
                !report->failure && !report->candidate_failure;
            auto result = std::exchange(compact_, {}).value().report;

            auto* turn = &*turn_;
            if (m::prompt_debug_failed(result.debug_failure) &&
                !m::prompt_debug_failed(turn->report.debug_failure))
                turn->report.debug_failure = result.debug_failure;
            if (installed) {
                auto next_epoch = memory_->read()->epoch();
                if (auto* epoch = std::get_if<pr::EpochObservation>(&next_epoch);
                    epoch && !epoch->cold() && available_ticket() &&
                    phase_.dispatch<E::ResumeActive>()) {
                    lease::access::make_rw(turn->input.epoch)
                        .assign(std::get<pr::EpochObservation>(transfer::move(next_epoch)));
                    turn->input.contributions.clear();
                    turn->input.surface.request_instructions.clear();
                    turn->projection.reset();
                    DialogueTicket ticket{session_, next_++, DialogueOperation::preflight};
                    turn->completion.emplace(ticket);
                    return DialogueActiveCompact{transfer::move(result), DialogueOpened{ticket}};
                }
                healthy = false;
                result.ready = false;
                result.failure.emplace(fault(DialogueCode::invariant));
            }
            if (turn->optional_compact && result.ready && !result.installed && !result.cancelled &&
                !turn->stop && !turn->report.cleanup)
                return keep_active(transfer::move(result));
            turn->report.failure.emplace(result.failure ? *result.failure
                                                        : fault(DialogueCode::history));
            if (result.cancelled || turn->stop)
                turn->report.cancelled = true;
            auto terminal = healthy && result.ready && !result.installed
                                ? request_close<E::AbortActive>()
                                : report_terminal(false);
            if (std::holds_alternative<DialogueCloseReady>(terminal))
                return DialogueActiveCompact{
                    transfer::move(result), std::get<DialogueCloseReady>(transfer::move(terminal))};
            if (std::holds_alternative<DialogueTurn>(terminal))
                return DialogueActiveCompact{transfer::move(result),
                                             std::get<DialogueTurn>(transfer::move(terminal))};
            return DialogueActiveCompact{transfer::move(result), fault(DialogueCode::invariant)};
        }
        if (!(report->ready ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Fault>()))
            return fault(DialogueCode::invariant);
        auto result = std::exchange(compact_, {}).value().report;

        return result;
    }
    DialogueStep finish_compact(bool healthy) {
        return finish_compact(healthy, {});
    }

    DialogueStep compact_bound(m::HostCatalogueBindingReceipt selected) {
        auto* current = &*compact_;
        auto* input = &current->input;
        if (selected.code != m::HostCatalogCode::ok || !selected.binding)
            return finish_compact(true, fault(DialogueCode::model, transfer::move(selected)));
        if (input->hot_compact && current->report.cancelled)
            return finish_compact(true);
        if (current->source.active_tail &&
            (!turn_ || selected.binding->endpoint != turn_->input.policy.endpoint ||
             selected.binding->digest != turn_->input.policy.digest ||
             selected.binding->generation != turn_->input.policy.generation))
            return finish_compact(true, fault(DialogueCode::stale));
        m::HostGenerationPolicyQuery policy{selected.binding->endpoint,
                                            selected.binding->digest,
                                            input->generation,
                                            input->policy,
                                            {},
                                            false,
                                            input->timestamp};
        std::optional<m::HostCataloguePreparation> preparation;
        if (handoff_ &&
            selected.binding->endpoint != handoff_->proposal.expected_active.value_or(""))
            return finish_compact(true, fault(DialogueCode::stale));
        (void)reconcile_pending_personal();
        const bool native_route = selected.compact_route &&
                                  selected.compact_route->mode == m::HostCompactMode::opaque_window;
        const bool native = handoff_ ? handoff_->strategy == m::SwitchStrategy::native_compact
                                     : native_route && !input->hot_compact;
        if (native && !native_route)
            return finish_compact(true, fault(DialogueCode::stale));
        if (native) {
            auto projection = OpaqueCompactProjection::prepare(
                &current->source, transfer::move(selected), transfer::move(policy), input->limits,
                input->run, input->frozen_tools, input->tool_choice);
            if (std::holds_alternative<h::TableOutcome>(projection))
                return finish_compact(
                    true, history_fault(std::get<h::TableOutcome>(transfer::move(projection))));
            auto* owned = &current->model_projection.emplace<OpaqueCompactProjection>(
                std::get<OpaqueCompactProjection>(transfer::move(projection)));
            preparation.emplace(owned->preparation());
        } else {
            load_personal_if_ready();
            using Projection = SemanticCompactProjection;
            auto projection = Projection::prepare(
                &current->source, transfer::move(selected), transfer::move(policy), input->limits,
                input->run,
                Projection::Routing{
                    .handoff =
                        handoff_ ? std::optional<m::HostPortableHandoff>{{handoff_->proposal.target,
                                                                          handoff_->history_budget}}
                                 : std::nullopt,
                    .hot = input->hot_compact},
                Projection::ToolSurface{input->frozen_tools, input->tool_choice},
                Projection::Retention{.accepts_candidates = current->input.memory_proposals,
                                      .personal = current->source.next_preamble &&
                                                          current->input.next_authors
                                                      ? personal_
                                                      : std::nullopt,
                                      .available = current->available_snapshots});
            if (std::holds_alternative<h::TableOutcome>(projection))
                return finish_compact(
                    true, history_fault(std::get<h::TableOutcome>(transfer::move(projection))));
            auto* owned = &current->model_projection.emplace<SemanticCompactProjection>(
                std::get<SemanticCompactProjection>(transfer::move(projection)));
            preparation.emplace(owned->preparation());
        }
        auto status = memory_->write->open_run(current);
        if (status != h::Status::ok)
            return finish_compact(
                true, fault(DialogueCode::history,
                            MemoryCheckpointAdmission{MemoryCheckpointCode::cut, {}, {}, status}));
        current->run_open = true;
        auto operation = model_operation<E::MeasureCompact>(DialogueOperation::compact_prepare,
                                                            transfer::move(preparation).value());
        if (std::holds_alternative<DialogueFault>(operation))
            return finish_compact(true, std::get<DialogueFault>(transfer::move(operation)));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep compact_prepared(m::HostCataloguePrepared value) {
        auto* current = &*compact_;
        if (auto* opaque = std::get_if<OpaqueCompactProjection>(&current->model_projection)) {
            if (value.attempt.value)
                current->opaque_attempt.emplace(value.attempt);
            auto bound = opaque->bind(transfer::move(value), current->input.timeout_ms);
            if (std::holds_alternative<m::Failure>(bound))
                return opaque_abort(model_fault(std::get<m::Failure>(transfer::move(bound))));
            if (std::holds_alternative<m::HostCataloguePrepared>(bound))
                return opaque_abort(fault(DialogueCode::model, std::get<m::HostCataloguePrepared>(
                                                                   transfer::move(bound))));
            auto operation = model_operation<E::DriveOpaque>(
                DialogueOperation::opaque_drive,
                std::get<m::BoundOpaqueAdvance>(transfer::move(bound)));
            if (std::holds_alternative<DialogueFault>(operation))
                return opaque_abort(std::get<DialogueFault>(transfer::move(operation)));
            return std::get<DialogueWait>(transfer::move(operation));
        }
        auto bound = std::get<SemanticCompactProjection>(current->model_projection)
                         .bind(transfer::move(value), current->input.timeout_ms);
        if (std::holds_alternative<m::Failure>(bound))
            return finish_compact(true, model_fault(std::get<m::Failure>(transfer::move(bound))));
        if (std::holds_alternative<m::HostCataloguePrepared>(bound))
            return finish_compact(true,
                                  fault(DialogueCode::model,
                                        std::get<m::HostCataloguePrepared>(transfer::move(bound))));
        if (current->input.hot_compact && current->report.cancelled)
            return finish_compact(true);
        auto operation = model_operation<E::OpenCompact>(
            DialogueOperation::compact_open,
            m::BoundHumanGenerate{{std::get<m::BoundGenerateOpening>(transfer::move(bound)),
                                   current->input.run + ":response", false},
                                  m::HumanGenerateKind::semantic_compact,
                                  current->prompt_debug});
        if (std::holds_alternative<DialogueFault>(operation))
            return finish_compact(true, std::get<DialogueFault>(transfer::move(operation)));
        current->report.extent = m::Extent::unknown;
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep compact_join_stream() {
        auto* current = &*compact_;
        auto operation = model_operation<E::JoinCompact>(
            DialogueOperation::compact_join,
            m::AsyncHumanClose{*current->stream, current->prompt_debug,
                               current->prompt_debug ? current->response : ir::ResponseRef{},
                               current->report.extent,
                               current->prompt_debug ? current->input.run + ":response"
                                                     : std::string{}});
        if (std::holds_alternative<DialogueFault>(operation)) {
            current->report.cleanup.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return finish_compact(false);
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep compact_observe() {
        auto* current = &*compact_;
        auto operation = model_operation<E::ObserveCompact>(DialogueOperation::compact_observe,
                                                            m::AsyncObserve{*current->stream});
        if (std::holds_alternative<DialogueFault>(operation)) {
            current->report.failure.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return compact_join_stream();
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep compact_opened(m::HostGenerateResult value) {
        auto* current = &*compact_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            current->report.extent = error->extent;
            return finish_compact(true, model_fault(std::get<m::Failure>(transfer::move(value))));
        }
        if (std::holds_alternative<m::MountReply>(value)) {
            current->report.extent = m::Extent::not_submitted;
            return finish_compact(
                true, fault(DialogueCode::model, std::get<m::MountReply>(transfer::move(value))));
        }
        auto opened = std::get<m::HostOpened>(transfer::move(value));
        current->report.debug_failure = opened.debug_failure;
        current->stream.emplace(opened.id);
        if (current->input.hot_compact && current->report.cancelled) {
            // The fixed bound hot opening has no submission before its first pull.
            current->report.extent = m::Extent::not_submitted;
            return compact_join_stream();
        }
        observe_cache(m::cache_status::opened(transfer::move(opened).evidence));
        return compact_observe();
    }
    DialogueStep compact_observed(m::Observed value) {
        auto* current = &*compact_;
        if (!std::holds_alternative<m::HostObservation>(value)) {
            current->report.failure.emplace(fault(DialogueCode::unsupported_response));
            return compact_join_stream();
        }
        auto semantic = std::get<m::HostObservation>(transfer::move(value)).value;
        if (std::holds_alternative<m::Completed>(semantic)) {
            current->report.extent = m::Extent::submitted;
            lease::access::make_rw(current->response)
                .assign(std::get<m::Completed>(transfer::move(semantic)).response);
            return compact_join_stream();
        }
        if (std::holds_alternative<m::Failure>(semantic)) {
            auto failure = std::get<m::Failure>(transfer::move(semantic));
            current->report.extent = failure.extent;
            current->report.failure.emplace(model_fault(transfer::move(failure)));
            return compact_join_stream();
        }
        if (std::holds_alternative<m::Cancelled>(semantic)) {
            current->report.cancelled = true;
            return compact_join_stream();
        }
        if (auto* activity = std::get_if<m::Activity>(&semantic)) {
            if (activity->wire_send || activity->http_status || activity->first_socket_frame)
                current->report.extent = m::Extent::submitted;
            if (current->input.hot_compact && current->report.cancelled)
                return compact_join_stream();
            return compact_observe();
        }
        current->report.failure.emplace(fault(DialogueCode::unsupported_response));
        return compact_join_stream();
    }
    DialogueStep compact_joined(m::HumanCloseReceipt value) {
        auto* current = &*compact_;
        auto* report = &current->report;
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(report->debug_failure))
            report->debug_failure = value.debug_failure;
        if (std::holds_alternative<m::Failure>(value.physical)) {
            report->cleanup.emplace(
                model_fault(std::get<m::Failure>(transfer::move(value).physical)));
            return finish_compact(false);
        }
        report->joined.emplace(std::get<m::Joined>(std::exchange(value.physical, {})));
        current->stream.reset();
        observe_accounting(report, std::exchange(value.accounting, {}));
        if (current->input.hot_compact &&
            (!value.cache_retirement ||
             !std::holds_alternative<m::CacheTurnRetired>(*value.cache_retirement))) {
            report->cleanup.emplace(value.cache_retirement && std::holds_alternative<m::Failure>(
                                                                  *value.cache_retirement)
                                        ? model_fault(std::get<m::Failure>(
                                              transfer::move(value).cache_retirement.value()))
                                        : fault(DialogueCode::invariant));
            return finish_compact(false);
        }
        if (report->failure || report->cancelled)
            return finish_compact(true);
        auto validated = std::get<SemanticCompactProjection>(current->model_projection)
                             .candidate(std::exchange(current->response, {}));
        if (std::holds_alternative<m::Failure>(validated))
            return finish_compact(true,
                                  model_fault(std::get<m::Failure>(transfer::move(validated))));
        if (std::holds_alternative<CompactCandidateFailure>(validated)) {
            report->candidate_failure.emplace(
                std::get<CompactCandidateFailure>(transfer::move(validated)));
            return finish_compact(true);
        }
        current->candidate.emplace<SemanticCompactCandidate>(
            std::get<SemanticCompactCandidate>(transfer::move(validated)));
        return stage_compact_candidate();
    }
    // Model admission owns count/describe/submit/successor order. This
    // resident consumer only joins each exact physical carrier, and grants
    // a single explicit compact submission when the model program permits.
    DialogueStep opaque_abort(std::optional<DialogueFault> failure) {
        auto* current = &*compact_;
        if (failure)
            current->report.failure.emplace(transfer::move(failure).value());
        if (!current->opaque_attempt)
            return finish_compact(true);
        if (current->stream)
            return finish_compact(false);
        auto operation = model_operation<E::FinishOpaque>(
            DialogueOperation::opaque_finish,
            m::compact::Finish{*current->opaque_attempt,
                               current->report.extent != m::Extent::not_submitted});
        if (std::holds_alternative<DialogueFault>(operation)) {
            current->report.cleanup.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return finish_compact(false);
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep opaque_finished(m::compact::FailureDisposition value) {
        auto* current = &*compact_;
        current->report.opaque_settlement.emplace(value);
        if (value == m::compact::FailureDisposition::invalid) {
            current->report.cleanup.emplace(fault(DialogueCode::invariant));
            return finish_compact(false);
        }
        current->opaque_attempt.reset();
        return finish_compact(true);
    }
    DialogueStep opaque_advance(bool submit) {
        auto* current = &*compact_;
        if (!current->opaque_attempt || current->stream)
            return finish_compact(false, fault(DialogueCode::invariant));
        if (submit && current->opaque_submission_credit)
            return opaque_abort(fault(DialogueCode::invariant));
        auto operation = model_operation<E::DriveOpaque>(
            DialogueOperation::opaque_drive,
            m::BoundOpaqueAdvance{*current->opaque_attempt,
                                  {},
                                  submit,
                                  m::GenerationAccounting::none,
                                  submit && current->prompt_debug ? current->input.run + ":response"
                                                                  : std::string{}});
        if (std::holds_alternative<DialogueFault>(operation))
            return opaque_abort(std::get<DialogueFault>(transfer::move(operation)));
        current->opaque_carrier_submit = submit;
        if (submit) {
            current->opaque_submission_credit = true;
            current->report.extent = m::Extent::unknown;
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep opaque_join_stream() {
        auto* current = &*compact_;
        auto outcome = current->report.cancelled ? m::OpaqueDebugOutcome::cancelled
                       : current->report.failure ? m::OpaqueDebugOutcome::refused
                                                 : m::OpaqueDebugOutcome::proposal;
        auto operation =
            current->opaque_carrier_submit
                ? model_operation<E::JoinOpaque>(
                      DialogueOperation::opaque_join,
                      m::AsyncHumanClose{*current->stream,
                                         current->prompt_debug,
                                         {},
                                         current->report.extent,
                                         current->prompt_debug ? current->input.run + ":response"
                                                               : std::string{},
                                         outcome})
                : model_operation<E::JoinOpaque>(DialogueOperation::opaque_join,
                                                 m::AsyncClose{*current->stream});
        if (std::holds_alternative<DialogueFault>(operation)) {
            current->report.cleanup.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return finish_compact(false);
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep opaque_observe() {
        auto* current = &*compact_;
        auto operation = model_operation<E::ObserveOpaque>(DialogueOperation::opaque_observe,
                                                           m::AsyncObserve{*current->stream});
        if (std::holds_alternative<DialogueFault>(operation)) {
            current->report.failure.emplace(std::get<DialogueFault>(transfer::move(operation)));
            return opaque_join_stream();
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep opaque_driven(m::CompactProgramResult value) {
        auto* current = &*compact_;
        auto* report = &current->report;
        if (auto* carrier = std::get_if<m::HostOpened>(&value)) {
            if (current->stream || !current->opaque_attempt)
                return finish_compact(false, fault(DialogueCode::invariant));
            current->stream.emplace(carrier->id);
            if (m::prompt_debug_failed(carrier->debug_failure) &&
                !m::prompt_debug_failed(report->debug_failure))
                report->debug_failure = carrier->debug_failure;
            return opaque_observe();
        }
        if (std::holds_alternative<m::CompactSubmitReady>(value))
            return opaque_advance(true);
        if (std::holds_alternative<m::compact::CatalogueResult>(value)) {
            // A finalized model result has already retired its native attempt.
            current->opaque_attempt.reset();
            if (!current->opaque_submission_credit || report->extent != m::Extent::submitted ||
                !report->joined)
                return finish_compact(false, fault(DialogueCode::invariant));
            auto candidate =
                std::get<OpaqueCompactProjection>(current->model_projection)
                    .candidate(std::get<m::compact::CatalogueResult>(transfer::move(value)));
            if (std::holds_alternative<m::Failure>(candidate))
                return finish_compact(true,
                                      model_fault(std::get<m::Failure>(transfer::move(candidate))));
            if (std::holds_alternative<CompactCandidateFailure>(candidate)) {
                report->candidate_failure.emplace(
                    std::get<CompactCandidateFailure>(transfer::move(candidate)));
                return finish_compact(true);
            }
            current->candidate.emplace<CompactOpaqueCandidate>(
                std::get<CompactOpaqueCandidate>(transfer::move(candidate)));
            return stage_compact_candidate();
        }
        if (auto* failure = std::get_if<m::Failure>(&value)) {
            log_model_failure(current->opaque_carrier_submit ? "compact_submit" : "compact_prepare",
                              &*failure);
            if (current->opaque_carrier_submit && report->extent != m::Extent::submitted)
                report->extent = failure->extent;
            return opaque_abort(model_fault(std::get<m::Failure>(transfer::move(value))));
        }
        if (std::holds_alternative<m::MountReply>(value)) {
            if (current->opaque_carrier_submit)
                report->extent = m::Extent::not_submitted;
            return opaque_abort(
                fault(DialogueCode::model, std::get<m::MountReply>(transfer::move(value))));
        }
        if (std::holds_alternative<m::compact::Step>(value))
            report->opaque_refusal.emplace(std::get<m::compact::Step>(transfer::move(value)));
        else if (auto* budget = std::get_if<m::budget::Reply>(&value))
            report->opaque_budget.emplace(*budget);
        else if (!std::holds_alternative<m::CompactNeedPending>(value))
            return opaque_abort(fault(DialogueCode::invariant));
        return opaque_abort(fault(DialogueCode::model));
    }
    DialogueStep opaque_observed(m::Observed value) {
        auto* current = &*compact_;
        auto* report = &current->report;
        if (auto* count = std::get_if<m::compact::CountReceipt>(&value)) {
            if (current->opaque_carrier_submit)
                report->failure.emplace(fault(DialogueCode::invariant));
            else if (count->step.action == m::compact::Action::refused) {
                report->opaque_refusal.emplace(count->step);
                report->failure.emplace(fault(DialogueCode::model));
            }
            return opaque_join_stream();
        }
        if (auto* proposal = std::get_if<m::OwnedCompactProposal>(&value)) {
            if (!current->opaque_carrier_submit || !proposal->output.value ||
                !proposal->marker.value)
                report->failure.emplace(fault(DialogueCode::invariant));
            else
                report->extent = m::Extent::submitted;
            return opaque_join_stream();
        }
        auto* observed = std::get_if<m::HostObservation>(&value);
        if (observed) {
            if (auto* activity = std::get_if<m::Activity>(&observed->value)) {
                if (current->opaque_carrier_submit &&
                    (activity->wire_send || activity->http_status || activity->first_socket_frame))
                    report->extent = m::Extent::submitted;
                return opaque_observe();
            }
            if (auto* error = std::get_if<m::Failure>(&observed->value)) {
                log_model_failure(
                    current->opaque_carrier_submit ? "compact_observe" : "compact_count", &*error);
                if (current->opaque_carrier_submit)
                    report->extent = error->extent;
                report->failure.emplace(model_fault(std::get<m::Failure>(
                    std::get<m::HostObservation>(transfer::move(value)).value)));
                return opaque_join_stream();
            }
            if (std::holds_alternative<m::Cancelled>(observed->value)) {
                report->cancelled = true;
                return opaque_join_stream();
            }
        }
        report->failure.emplace(fault(DialogueCode::unsupported_response));
        return opaque_join_stream();
    }
    DialogueStep opaque_accounted(m::HumanCloseReceipt value) {
        if (!compact_->opaque_carrier_submit)
            return finish_compact(false, fault(DialogueCode::invariant));
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(compact_->report.debug_failure))
            compact_->report.debug_failure = value.debug_failure;
        if (std::holds_alternative<m::Joined>(value.physical))
            observe_accounting(&compact_->report, std::exchange(value.accounting, {}));
        return opaque_joined(transfer::move(value).physical);
    }
    DialogueStep opaque_joined(m::CloseResult value) {
        auto* current = &*compact_;
        auto* report = &current->report;
        if (std::holds_alternative<m::Failure>(value)) {
            report->cleanup.emplace(model_fault(std::get<m::Failure>(transfer::move(value))));
            return finish_compact(false);
        }
        report->joined.emplace(std::get<m::Joined>(transfer::move(value)));
        ++report->opaque_joins;
        current->stream.reset();
        if (report->failure || report->cancelled)
            return opaque_abort({});
        return opaque_advance(false);
    }
    DialogueStep stage_compact_candidate() {
        auto* current = &*compact_;
        if (current->stream || current->opaque_attempt || !current->report.joined ||
            current->report.extent != m::Extent::submitted)
            return finish_compact(false, fault(DialogueCode::invariant));
        // The current epoch is the recovery proof for a durable profile update.
        // Keep it until SQLite has promoted the update, including for opaque Compact.
        if (pending_personal_ && pending_personal_->durable && !reconcile_pending_personal())
            return finish_compact(true, fault(DialogueCode::storage));
        std::string identity;
        if (auto* text = std::get_if<SemanticCompactCandidate>(&current->candidate))
            identity.assign(text->value.identity);
        else if (auto* opaque = std::get_if<CompactOpaqueCandidate>(&current->candidate))
            identity.assign(opaque->identity);
        else
            return finish_compact(false, fault(DialogueCode::invariant));
        if (!current->available_snapshots.empty()) {
            auto* text = std::get_if<SemanticCompactCandidate>(&current->candidate);
            auto keep = text ? text->value.retained
                             : visible_snapshot_handles(
                                   &std::get<CompactOpaqueCandidate>(current->candidate).replay,
                                   &current->available_snapshots);
            if (!keep.empty()) {
                // Rebuild the detached successor only when the validated result
                // selected handles. No live owner changes before durable publication.
                const auto count = current->source.source_pin.value->turns.size();
                auto plan = memory_->read()->logical_cut(count);
                if (std::holds_alternative<h::TableOutcome>(plan))
                    return finish_compact(
                        true, history_fault(std::get<h::TableOutcome>(transfer::move(plan))));
                auto facts = memory_->read()->snapshot_cut(count);
                if (std::holds_alternative<h::TableOutcome>(facts))
                    return finish_compact(
                        true, history_fault(std::get<h::TableOutcome>(transfer::move(facts))));
                auto cut = std::get<SnapshotCompactCut>(transfer::move(facts));
                if (!passive_plan_ || !passive_modules_ || !cut.retain(&keep))
                    return finish_compact(true, fault(DialogueCode::reference_owner));
                auto prepared = passive_plan_->prepare_snapshot_compact(
                    &*passive_modules_, std::get<h::LogicalResultCut>(transfer::move(plan)),
                    transfer::move(cut));
                if (std::holds_alternative<PassiveModuleFault>(prepared))
                    return finish_compact(
                        true, fault(DialogueCode::module_state,
                                    std::get<PassiveModuleFault>(transfer::move(prepared))));
                current->retirement.emplace(
                    std::get<PassiveRetirementCandidate>(transfer::move(prepared)));
                auto checked = memory_->read()->admit_retirement(count, &*current->retirement);
                if (checked.code != MemoryCheckpointCode::ok)
                    return finish_compact(true,
                                          fault(DialogueCode::storage, transfer::move(checked)));
            }
        }
        auto status = memory_->write->ready_run(current->input.run, identity);
        if (status != h::Status::ok)
            return finish_compact(
                false, fault(DialogueCode::history,
                             MemoryCheckpointAdmission{MemoryCheckpointCode::cut, {}, {}, status}));
        if (!available_ticket())
            return finish_compact(true, fault(DialogueCode::exhausted));
        stage_personal(current);
        auto receipt = memory_->read()->archive(journal_.get(), current, transfer::move(identity));
        auto operation =
            storage_operation<E::ArchiveCompact>(DialogueOperation::compact_archive, receipt);
        if (std::holds_alternative<DialogueFault>(operation))
            return finish_compact(true, std::get<DialogueFault>(transfer::move(operation)));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep compact_archived(MemoryArchiveJoin value) {
        auto* current = &*compact_;
        current->report.stage.emplace(transfer::move(value));
        auto* stage = &*current->report.stage;
        if (!stage->transport.ok() || !stage->staged)
            return finish_compact(false, fault(DialogueCode::storage));
        if (!available_ticket())
            return finish_compact(false, fault(DialogueCode::exhausted));
        auto modules = capture_modules();
        if (std::holds_alternative<DialogueFault>(modules))
            return finish_compact(false, std::get<DialogueFault>(transfer::move(modules)));
        std::optional<LogicalRetirementProof> proof;
        std::optional<SnapshotCompactProof> snapshots;
        std::optional<std::unique_ptr<PassiveCheckpointModules>> successor;
        if (current->retirement) {
            if (!current->retirement->matches_source(&(std::get<PassiveContributions>(modules))))
                return finish_compact(
                    false, fault(DialogueCode::storage,
                                 MemoryCheckpointAdmission{MemoryCheckpointCode::reference_owner}));
            auto retirement = std::exchange(current->retirement, {}).value();
            successor.emplace(std::exchange(retirement.modules, {}));
            modules.emplace<PassiveContributions>(std::exchange(retirement.contributions, {}));
            if (retirement.snapshots)
                snapshots.emplace(std::exchange(retirement.snapshots, {}).value());
            proof.emplace(transfer::move(retirement).proof);
        }
        auto install = memory_->write->install(
            journal_.get(), current, std::get<PassiveContributions>(transfer::move(modules)),
            transfer::move(proof), transfer::move(snapshots));
        auto receipt = install.admission;
        current->report.installed = install.installed;
        if (install.installed) {
            current->run_open = false;
            if (turn_ && install.active_successor.value) {
                // A cut before the first sample retains the entire active record,
                // including any snapshot carried by its opening observation.
                turn_->active.value = install.active_successor.value;
                if (current->source.source_pin.value->cut.intra)
                    turn_->captures.clear();
                turn_->sealed_round_through.clear();
                lease::access::make_rw(turn_->side_round_prefix).assign({});
            }
            if (successor)
                passive_modules_.reset(successor->release());
        }

        current->report.install.emplace(transfer::move(install));
        if (!current->report.installed)
            return finish_compact(false, fault(DialogueCode::storage, receipt));
        auto operation =
            storage_operation<E::SaveCompact>(DialogueOperation::compact_save, receipt);
        if (std::holds_alternative<DialogueFault>(operation))
            return finish_compact(false, std::get<DialogueFault>(transfer::move(operation)));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep compact_saved(MemorySaveJoin value) {
        auto* current = &*compact_;
        current->report.checkpoint.emplace(transfer::move(value));
        auto* checkpoint = &*current->report.checkpoint;
        if (!checkpoint->transport.ok() || !checkpoint->reply.failure.ok())
            return finish_compact(false,
                                  fault(DialogueCode::storage, checkpoint->transport.ok()
                                                                   ? checkpoint->reply.failure
                                                                   : checkpoint->transport));
        if (current->personal_epoch) {
            auto* text = std::get_if<SemanticCompactCandidate>(&current->candidate);
            if (text && text->personal) {
                // The card is already pinned in the durable epoch. Advance the
                // authoritative snapshot and record any deferred SQLite promotion.
                personal_.emplace(
                    personal_semantics::Snapshot{text->personal->base + 1, text->personal->text});
                if (personal_store_->resolve(*current->personal_epoch, true))
                    pending_personal_.reset();
                else {
                    pending_personal_.emplace(
                        personal_semantics::PendingSettlement{*current->personal_epoch, true});
                    std::fputs("personal semantics publication deferred for reconciliation\n",
                               stderr);
                }
            }
        }
        if (!available_ticket())
            return finish_compact(false, fault(DialogueCode::exhausted));
        std::optional<p::snapshot_retirement::Plan> cleanup;
        if (passive_modules_ && passive_modules_->pending_snapshot_retirements()) {
            auto prepared = passive_plan_->prepare_snapshot_cleanup(&*passive_modules_);
            if (std::holds_alternative<PassiveModuleFault>(prepared))
                return finish_compact(
                    false, fault(DialogueCode::module_state,
                                 std::get<PassiveModuleFault>(transfer::move(prepared))));
            auto result = std::get<PassiveSnapshotCleanupCandidate>(transfer::move(prepared));
            current->cleanup_candidate.reset(result.modules.release());
            cleanup.emplace(transfer::move(result).plan);
        }
        auto receipt = memory_->write->reconcile(journal_.get(), transfer::move(cleanup));
        auto operation =
            storage_operation<E::ReconcileCompact>(DialogueOperation::compact_reconcile, receipt);
        if (std::holds_alternative<DialogueFault>(operation))
            return finish_compact(false, std::get<DialogueFault>(transfer::move(operation)));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep compact_reconciled(MemoryArchiveReconcileJoin value) {
        auto* current = &*compact_;
        current->report.reconciliation.emplace(transfer::move(value));
        auto* receipt = &*current->report.reconciliation;
        if (!archive_complete(receipt))
            return finish_compact(false, fault(DialogueCode::storage));
        if (bool(current->cleanup_candidate) != bool(receipt->cleanup))
            return finish_compact(false, fault(DialogueCode::invariant));
        if (current->cleanup_candidate)
            passive_modules_.reset(current->cleanup_candidate.release());
        return finish_compact(true);
    }
    DialogueStep restore_fault(DialogueFault error) {
        starting_.reset();
        cleanup_candidate_.reset();
        if (pending_ || !phase_.dispatch<E::Fault>())
            return fault(DialogueCode::invariant);
        return error;
    }
    DialogueStep reconcile_restored() {
        if (!starting_ || !available_ticket())
            return restore_fault(fault(DialogueCode::exhausted));
        std::unique_ptr<PassiveCheckpointModules> candidate;
        std::optional<p::snapshot_retirement::Plan> cleanup;
        if (!passive_modules_ || !passive_plan_ || cleanup_candidate_)
            return restore_fault(fault(DialogueCode::invariant));
        if (passive_modules_->pending_snapshot_retirements()) {
            auto prepared = passive_plan_->prepare_snapshot_cleanup(&*passive_modules_);
            if (std::holds_alternative<PassiveModuleFault>(prepared))
                return restore_fault(fault(DialogueCode::module_state,
                                           std::get<PassiveModuleFault>(transfer::move(prepared))));
            auto result = std::get<PassiveSnapshotCleanupCandidate>(transfer::move(prepared));
            candidate.reset(result.modules.release());
            cleanup.emplace(transfer::move(result).plan);
        }
        auto receipt = memory_->write->reconcile(journal_.get(), transfer::move(cleanup));
        auto operation =
            storage_operation<E::ReconcileRestored>(DialogueOperation::restore_reconcile, receipt);
        if (std::holds_alternative<DialogueFault>(operation))
            return restore_fault(std::get<DialogueFault>(transfer::move(operation)));
        cleanup_candidate_.reset(candidate.release());
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep restored_active_saved(MemorySaveJoin value) {
        if (!starting_ || !starting_->interrupted_turns)
            return restore_fault(fault(DialogueCode::invariant));
        if (!value.transport.ok() || !value.reply.failure.ok())
            return restore_fault(fault(DialogueCode::storage, value.transport.ok()
                                                                  ? value.reply.failure
                                                                  : value.transport));
        if (!value.reply.changed || value.reply.sequence != starting_->sequence + 1)
            return restore_fault(fault(DialogueCode::invariant));
        starting_->sequence = value.reply.sequence;
        // Archive membership requires closed records and the exact durable cut.
        // Reconcile only the newly authenticated recovery checkpoint.
        return reconcile_restored();
    }
    DialogueStep restored(MemoryRestoreJoin value) {
        if (!value.transport.ok() || !value.recovery) {
            if (!phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return fault(DialogueCode::storage, value.transport);
        }
        auto result = transfer::move(value).recovery.value();
        std::unique_ptr<ColdMemory> memory;
        bool existed = result.code == ColdRestoreCode::prepared;
        if (existed)
            memory.reset(result.memory.release());
        else if (result.code == ColdRestoreCode::absent) {
            auto empty = empty_memory();
            if (auto* code = std::get_if<ColdRestoreCode>(&empty)) {
                result.code = *code;
                if (!phase_.dispatch<E::Fault>())
                    return fault(DialogueCode::invariant);
                return fault(DialogueCode::recovery, recovery_evidence(transfer::move(result)));
            }
            memory.reset(std::get<std::unique_ptr<ColdMemory>>(transfer::move(empty)).release());
        }
        if (!memory || !memory->records || !memory->cut || !memory->metadata)
            return restore_fault(
                fault(DialogueCode::recovery, recovery_evidence(transfer::move(result))));
        if (!memory->references.outcome || memory->references.legacy)
            return restore_fault(fault(DialogueCode::reference_owner));
        restore_personal(&*memory);
        WorkingHistory working(transfer::move(memory));
        auto repaired = working.recover(passive_plan_.get(), repair_root_,
                                        std::exchange(result.module_shell, {}), existed);
        if (std::holds_alternative<DialogueFault>(repaired))
            return restore_fault(std::get<DialogueFault>(transfer::move(repaired)));
        auto recovered = std::get<RepairedHistory>(transfer::move(repaired));
        auto interrupted = recovered.interrupted;
        passive_modules_.reset(recovered.modules.release());
        memory_.emplace(transfer::move(working));
        if (interrupted) {
            if (!available_ticket())
                return restore_fault(fault(DialogueCode::exhausted));
            starting_.emplace(DialogueStarted{result.sequence, existed, {}, interrupted});
            auto operation = begin_point_save<E::RecoverActive>(DialogueOperation::restore_save,
                                                                "restart_recovery");
            if (std::holds_alternative<DialogueFault>(operation))
                return restore_fault(std::get<DialogueFault>(transfer::move(operation)));
            return std::get<DialogueWait>(transfer::move(operation));
        }
        // Existing current checkpoint: settle crash-left archive debt before
        // admitting ingress. The synthesized legacy cut remains a cold path.
        if (existed && result.persisted_cut && !result.upgraded) {
            starting_.emplace(DialogueStarted{result.sequence, true});
            return reconcile_restored();
        }
        if (passive_modules_->pending_snapshot_retirements())
            return restore_fault(fault(DialogueCode::reference_owner));
        if (!phase_.dispatch<E::Restored>())
            return fault(DialogueCode::invariant);
        return DialogueStarted{result.sequence, existed};
    }
    DialogueStep restore_reconciled(MemoryArchiveReconcileJoin value) {
        if (!starting_)
            return fault(DialogueCode::invariant);
        auto started = std::exchange(starting_, {}).value();

        if (!archive_complete(&value))
            return restore_fault(fault(DialogueCode::storage, transfer::move(value)));
        if (bool(cleanup_candidate_) != bool(value.cleanup))
            return restore_fault(fault(DialogueCode::invariant));
        if (cleanup_candidate_) {
            // Memory joined the exact committed acknowledgement sequence. The
            // detached replacement and its durable representation publish together.
            started.sequence = value.cleanup->journal.sequence;
            passive_modules_.reset(cleanup_candidate_.release());
        }
        started.reconciliation.emplace(transfer::move(value));
        if (!phase_.dispatch<E::Restored>())
            return fault(DialogueCode::invariant);
        return started;
    }
    template <E Event>
    std::variant<DialogueWait, DialogueFault> begin_point_save(DialogueOperation operation,
                                                               std::string stage) {
        auto modules = capture_checkpoint_modules();
        if (std::holds_alternative<DialogueFault>(modules))
            return std::get<DialogueFault>(transfer::move(modules));
        auto captured = std::get<PassiveCheckpointCapture>(transfer::move(modules));
        auto receipt =
            memory_->write->save(journal_.get(), transfer::move(stage), transfer::move(captured));
        return storage_operation<Event>(operation, receipt);
    }
    MemorySaveJoin take_checkpoint(std::uint64_t ticket) {
        auto joined = journal_->take_save(ticket);
        auto* ack = &joined.reply.inbox;
        if (!joined.ready || ack->ids.empty())
            return joined;
        if (!ack->status.ok()) {
            stdio::line(stderr, {"Native background inbox ACK deferred (sqlite=",
                                 std::to_string(ack->status.sqlite),
                                 " system=", std::to_string(ack->status.system),
                                 " cleanup=", std::to_string(ack->status.cleanup), ")"});
            return joined;
        }
        auto cleared = memory_->write->acknowledge(std::exchange(ack->ids, {}));
        if (cleared.code != p::memory_metadata::Code::ok)
            stdio::line(stderr, {"Native background inbox ACK retirement deferred (metadata=",
                                 std::to_string(static_cast<int>(cleared.code)), ")"});
        return joined;
    }
    static DialoguePersistencePoint persistence_point(MemorySaveJoin value) {
        if (!value.transport.ok() || !value.reply.failure.ok())
            return fault(DialogueCode::storage,
                         value.transport.ok() ? value.reply.failure : value.transport);
        return DialogueCheckpoint{value.reply.sequence, value.reply.changed};
    }
    template <E Event> DialogueStep opening_point(DialogueOpeningPoint point) {
        if (pending_ || !turn_ || turn_->completion || !available_ticket() ||
            !phase_.dispatch<Event>())
            return fault(DialogueCode::invariant);
        DialogueTicket ticket{session_, next_++, DialogueOperation::preflight};
        turn_->completion.emplace(ticket);
        return DialogueOpened{ticket, transfer::move(point)};
    }
    DialogueStep opening_saved(MemorySaveJoin value) {
        return opening_point<E::OpeningSaveJoined>(persistence_point(transfer::move(value)));
    }
    void pin_round_prefix() {
        // Pin the exact projection at seal, not a later view of the active
        // record: the next interjection or tool batch belongs to R.
        auto sealed = memory_->write->round_prefix(&*turn_);
        if (sealed && sealed->count) {
            if (turn_->batch_round) {
                std::optional<std::string_view> through;
                for (auto slice : sealed->slices()) {
                    auto messages = slice.messages();
                    if (!messages.empty())
                        through.emplace(
                            messages[static_cast<std::ptrdiff_t>(messages.size() - 1)].message_id);
                }
                if (through && !through->empty())
                    turn_->sealed_round_through.assign(*through);
            }
            lease::access::make_rw(turn_->side_round_prefix).assign(transfer::move(sealed));
        }
    }
    template <E Event> DialogueStep round_point(DialoguePersistencePoint point) {
        if (pending_ || !turn_ || !turn_->accepted || turn_->completion || !available_ticket() ||
            !phase_.dispatch<Event>())
            return fault(DialogueCode::invariant);
        if (!turn_->input.transient && !std::holds_alternative<DialogueFault>(point))
            pin_round_prefix();
        DialogueTicket ticket{session_, next_++, DialogueOperation::close_record};
        turn_->completion.emplace(ticket);
        return DialogueCloseReady{ticket,
                                  turn_->accepted,
                                  transfer::move(point),
                                  turn_->report.failure,
                                  turn_->report.cleanup,
                                  turn_->report.extent,
                                  turn_->report.cancelled,
                                  turn_->prompt_debug,
                                  turn_->batch_round};
    }
    DialogueStep round_saved(MemorySaveJoin value) {
        return round_point<E::RoundSaveJoined>(persistence_point(transfer::move(value)));
    }
    DialogueStep round_flushed(MemorySaveJoin value) {
        if (!turn_ || !turn_->pending_prepared)
            return fault(DialogueCode::invariant);
        auto receipt = std::exchange(turn_->pending_prepared, {}).value();

        if (!value.transport.ok() || !value.reply.failure.ok())
            return fail_before_stream(fault(DialogueCode::storage, value.transport.ok()
                                                                       ? value.reply.failure
                                                                       : value.transport));
        if (!phase_.dispatch<E::RoundDrained>())
            return fail_before_stream(fault(DialogueCode::invariant));
        return prepared(transfer::move(receipt));
    }
    DialogueStep saved(MemorySaveJoin value) {
        auto* report = &turn_->report;
        if (!value.transport.ok() || !value.reply.failure.ok()) {
            report->persistence.emplace(fault(DialogueCode::storage, value.transport.ok()
                                                                         ? value.reply.failure
                                                                         : value.transport));
            return report_terminal(false);
        }
        report->checkpoint.emplace(DialogueCheckpoint{value.reply.sequence, value.reply.changed});
        return report_terminal(true);
    }

  public:
    Impl(std::string root, p::Key key, ColdRestoreInput descriptors, unsigned capacity)
        : repair_root_(descriptors.repair_root) {
        auto bound = PassiveCheckpointPlan::bind(
            descriptors.descriptors.current,
            (std::filesystem::path(root) / "data/result-snapshots").string());
        if (std::holds_alternative<PassiveModuleFault>(bound)) {
            graph_fault_.emplace(fault(DialogueCode::module_state,
                                       std::get<PassiveModuleFault>(transfer::move(bound))));
            return;
        }
        passive_plan_.reset(
            std::get<std::unique_ptr<PassiveCheckpointPlan>>(transfer::move(bound)).release());
        if (descriptors.passive_artifacts)
            lease::access::make_rw(personal_store_)
                .assign(std::make_unique<personal_semantics::Store>(
                    descriptors.passive_artifacts->path));
        lease::access::make_rw(journal_).assign(std::make_unique<MemoryCheckpoint>(
            transfer::move(root), transfer::move(key), transfer::move(descriptors)));
        lease::access::make_rw(model_).assign(std::make_unique<m::ModelHostPort>(capacity));
    }
    std::variant<ModelObservation, DialogueFault> inspect_model(std::uint64_t generation) const {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (!generation || generation != public_generation_ || !public_summaries_)
            return fault(DialogueCode::stale);
        ModelObservation result{*public_summaries_,    observed_active_, observed_effort_, {}, {},
                                usage_observed_.view()};
        if (turn_ && effort_route_) {
            if (turn_->root_effort)
                result.root.emplace(*turn_->root_effort);
            else
                result.root.reset();
            auto const* r = &*effort_route_;
            auto pin = memory_->read()->effort_pin(r);
            if (!pin.outcome)
                result.pin_unavailable = true;
            else if (!pin.payload.empty()) {
                auto doc = ir::parse_json(pin.payload);
                auto* value = std::get_if<ir::Json>(&doc);
                if (!value || !value->contains("effective") || !(*value)["effective"].is_string())
                    result.pin_unavailable = true;
                else
                    result.applied.emplace((*value)["effective"].get<std::string>());
            }
        }
        return result;
    }
    history::TableFrozenSpan diagnostic_history() const {
        if (!on_owner())
            return {{history::TableCode::wrong_owner, "foreign diagnostic owner"}};
        if (!memory_)
            return {{history::TableCode::invalid, "memory not ready"}};
        return memory_->read()->diagnostic_history();
    }
    std::variant<DialogueStatus, DialogueFault> status() const {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        auto phase = phase_.state();
        std::string activity;
        if (side_.faulted())
            activity.assign("faulted");
        else if (phase == S::Ready)
            activity.assign(side_.busy() ? "in_turn (processing a side question)" : "idle");
        else if (phase == S::Faulted)
            activity.assign("faulted");
        else if (phase == S::Closed)
            activity.assign("closed");
        else if (phase == S::Boot || phase == S::Restoring || phase == S::RestoreSaving ||
                 phase == S::RestoreReconciling)
            activity.assign("starting");
        else if (phase == S::Saving || phase == S::ClosingRecord || phase == S::SealingRound ||
                 phase == S::RoundSettled)
            activity.assign("finalizing (finishing a turn)");
        else if (turn_)
            activity.assign("in_turn (processing a turn)");
        else if (compact_ || handoff_ || phase == S::Resetting)
            activity.assign("memory_maintenance (sleeping)");
        else
            activity.assign("control");
        auto count = memory_ ? memory_->read()->record_count() : std::nullopt;
        DialogueStatus result{transfer::move(activity),
                              (turn_ ? 1u : 0u) + (side_.busy() ? 1u : 0u),
                              settings_observed_ ? observed_active_ : std::nullopt,
                              settings_observed_ ? observed_effort_ : std::nullopt,
                              {},
                              usage_observed_.view(),
                              passive_modules_ ? passive_modules_->pending_snapshot_retirements()
                                               : 0,
                              journal_ ? std::optional{journal_->observation()} : std::nullopt,
                              {},
                              count};
        // Only detached public catalogue facts. Never issue a model inspection or read the prompt here.
        if (result.endpoint && result.endpoint == cache_endpoint_ && last_cache_)
            result.prompt_cache_policy.emplace(*last_cache_);
        if (result.endpoint && public_generation_ && public_summaries_) {
            for (auto summary = (*public_summaries_).cbegin();
                 summary != (*public_summaries_).cend(); ++summary) {
                auto doc = ir::parse_json(*summary);
                auto* row = std::get_if<ir::Json>(&doc);
                if (!row || !row->is_object() || (*row)["enabled"] != true ||
                    (*row)["endpoint_id"] != *result.endpoint)
                    continue;
                if ((*row)["model_id"].is_string())
                    result.active_model.emplace((*row)["model_id"].get<std::string>());
                if (result.prompt_cache_policy && result.prompt_cache_policy->decision.empty() &&
                    (*row)["prompt_cache_policy"].is_object()) {
                    auto policy = std::exchange((*row)["prompt_cache_policy"], {});
                    result.prompt_cache_policy->dialect.assign(
                        policy.value("dialect", "unavailable"));
                    result.prompt_cache_policy->decision.assign(policy.value("decision", ""));
                }
                if ((*row)["context_window"].is_string()) {
                    auto raw = (*row)["context_window"].get<std::string>();
                    std::uint64_t limit{};
                    auto end = raw.data() + raw.size();
                    auto parsed = std::from_chars(raw.data(), end, limit);
                    if (parsed.ec == std::errc{} && parsed.ptr == end && limit)
                        result.context_window.emplace(limit);
                }
                break;
            }
        }
        return result;
    }
    DialogueStep start() {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (phase_.state() != S::Boot || pending_)
            return fault(DialogueCode::busy);
        if (graph_fault_) {
            if (!phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return std::exchange(graph_fault_, {}).value();
        }
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        auto status = model_->status();
        if (!status) {
            if (!phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return fault(DialogueCode::model, status);
        }
        // Cold-only ledger configuration, before the first generation.
        auto timestamp = dialogue_timestamp();
        if (!timestamp) {
            if (!phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return fault(DialogueCode::usage, m::usage::Code::unavailable);
        }
        auto configured = model_->apply_usage(
            m::usage::Configure{"joined_human_model_submissions", *transfer::move(timestamp)});
        auto observed = configured.code == m::usage::Code::ok && configured.accepted
                            ? model_->apply_usage(m::usage::ReadSnapshot{})
                            : transfer::move(configured);
        auto usage = usage_observed_.accept(transfer::move(observed));
        if (usage != m::usage::Code::ok) {
            if (!phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return fault(DialogueCode::usage, usage);
        }
        auto receipt =
            storage_operation<E::Restore>(DialogueOperation::restore, journal_->begin_restore());
        if (std::holds_alternative<DialogueFault>(receipt)) {
            if (!pending_ && !phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return std::get<DialogueFault>(transfer::move(receipt));
        }
        return std::get<DialogueWait>(transfer::move(receipt));
    }
    std::variant<m::HostCatalogReceipt, DialogueFault> configure(m::HostCatalogUpdate input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_)
            return fault(DialogueCode::busy);
        reset_offer_.reset();
        // The independent owner only accepts fully bound catalogue entries.
        // A turn cannot supply or replace its endpoint configuration.
        input.require_bound_sources = true;
        advice_.reset();
        auto receipt = model_->configure_catalog(transfer::move(input));
        observe_catalogue(&receipt);
        if (settings_bound_)
            settings_observed_ = false;
        return receipt;
    }
    std::variant<m::HostPersistedCatalogueReceipt, DialogueFault>
    configure_persisted(m::HostPersistedCatalogueQuery input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_)
            return fault(DialogueCode::busy);
        reset_offer_.reset();
        advice_.reset();
        auto receipt = model_->configure_persisted_catalogue(transfer::move(input));
        if (auto* published = std::get_if<m::HostCatalogReceipt>(&receipt))
            observe_catalogue(&*published);
        if (settings_bound_)
            settings_observed_ = false;
        return receipt;
    }
    std::variant<m::CloseResult, DialogueFault>
    configure_secret_store(security::SecretStoreSetup input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_)
            return fault(DialogueCode::busy);
        reset_offer_.reset();
        return model_->configure_secrets(transfer::move(input));
    }
    std::variant<pr::EpochObservation, DialogueFault> epoch() {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (phase_.state() == S::Faulted && terminal_storage_fault_)
            return *terminal_storage_fault_;
        if (phase_.state() != S::Ready || pending_ || paid_cancel_)
            return fault(DialogueCode::busy);
        auto value = memory_->read()->epoch();
        if (std::holds_alternative<pr::EpochFailure>(value))
            return fault(DialogueCode::prompt, std::get<pr::EpochFailure>(transfer::move(value)));
        return std::get<pr::EpochObservation>(transfer::move(value));
    }
    std::variant<pr::EpochObservation, DialogueFault> side_epoch() {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!side_available())
            return fault(DialogueCode::busy);
        auto value = memory_->read()->epoch();
        if (std::holds_alternative<pr::EpochFailure>(value))
            return fault(DialogueCode::prompt, std::get<pr::EpochFailure>(transfer::move(value)));
        return std::get<pr::EpochObservation>(transfer::move(value));
    }
    std::variant<pr::CompactProjection, DialogueFault>
    capture_compact(std::optional<std::vector<pr::EpochContribution>> next_authors, bool hot) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ || turn_ ||
            paid_cancel_)
            return fault(DialogueCode::busy);
        auto captured = memory_->read()->compact_projection(transfer::move(next_authors), hot);
        if (std::holds_alternative<h::TableOutcome>(captured))
            return history_fault(std::get<h::TableOutcome>(transfer::move(captured)));
        if (std::holds_alternative<pr::EpochFailure>(captured))
            return fault(DialogueCode::prompt,
                         std::get<pr::EpochFailure>(transfer::move(captured)));
        return std::get<pr::CompactProjection>(transfer::move(captured));
    }
    std::variant<DialogueResetOffer, DialogueFault> offer_reset(bool clear_personal) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_ || turn_ || compact_ || handoff_)
            return fault(DialogueCode::busy);
        auto current = journal_->view();
        if (current.code != MemoryCheckpointCode::ok || !current.sequence)
            return fault(DialogueCode::storage);
        auto observed = epoch();
        if (std::holds_alternative<DialogueFault>(observed))
            return std::get<DialogueFault>(transfer::move(observed));
        auto epoch_value = std::get<pr::EpochObservation>(transfer::move(observed));
        auto now = std::chrono::steady_clock::now();
        if (reset_offer_ && reset_offer_->expires > now &&
            reset_offer_->offer.sequence == *current.sequence &&
            reset_offer_->offer.clear_personal == clear_personal &&
            reset_offer_->epoch.same(&epoch_value)) {
            lease::access::make_rw(reset_offer_->expires).assign(now + std::chrono::seconds(60));
            return reset_offer_->offer;
        }
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        advice_.reset();
        DialogueResetOffer offer{
            {session_, next_++, DialogueOperation::reset_offer}, *current.sequence, clear_personal};
        reset_offer_.emplace(
            ResetPermit{offer, transfer::move(epoch_value), now + std::chrono::seconds(60)});
        return offer;
    }
    std::optional<DialogueFault> cancel_reset_offer() {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        reset_offer_.reset();
        return {};
    }
    struct ResetPayload {
        PassiveContributions contributions;
        std::optional<LogicalRetirementProof> proof;
        std::optional<SnapshotResetProof> snapshot_proof;
        std::optional<p::snapshot_retirement::Plan> cleanup;
    };
    struct ResetWorkspace {
        std::unique_ptr<PassiveCheckpointModules> fresh, cleaned;
        [[nodiscard]] std::variant<ResetPayload, DialogueFault>
        prepare(PassiveCheckpointPlan* passive_plan_, PassiveCheckpointModules* passive_modules_,
                h::LogicalResultCut cut) {

            ResetPayload payload;
            if (passive_modules_->has_snapshot_records()) {
                auto prepared =
                    passive_plan_->prepare_snapshot_reset(&*passive_modules_, transfer::move(cut));
                if (std::holds_alternative<PassiveModuleFault>(prepared))
                    return fault(DialogueCode::module_state,
                                 std::get<PassiveModuleFault>(transfer::move(prepared)));
                auto result = std::get<PassiveSnapshotResetCandidate>(transfer::move(prepared));
                fresh.reset(result.modules.release());
                lease::access::make_rw(payload.contributions)
                    .assign(std::exchange(result.contributions, {}));
                payload.proof.emplace(result.logical);
                payload.snapshot_proof.emplace(transfer::move(result).snapshots);
            } else if (!cut.before.empty()) {
                auto prepared = passive_plan_->prepare_result_retirement(&*passive_modules_,
                                                                         transfer::move(cut));
                if (std::holds_alternative<PassiveModuleFault>(prepared))
                    return fault(DialogueCode::module_state,
                                 std::get<PassiveModuleFault>(transfer::move(prepared)));
                auto result = std::get<PassiveRetirementCandidate>(transfer::move(prepared));
                fresh.reset(result.modules.release());
                lease::access::make_rw(payload.contributions)
                    .assign(std::exchange(result.contributions, {}));
                payload.proof.emplace(transfer::move(result).proof);
            } else {
                auto prepared = passive_plan_->restore({}, false);
                if (std::holds_alternative<PassiveModuleFault>(prepared))
                    return fault(DialogueCode::module_state,
                                 std::get<PassiveModuleFault>(transfer::move(prepared)));
                fresh.reset(
                    std::get<std::unique_ptr<PassiveCheckpointModules>>(transfer::move(prepared))
                        .release());
                auto captured = fresh->capture();
                if (std::holds_alternative<PassiveModuleFault>(captured))
                    return fault(DialogueCode::module_state,
                                 std::get<PassiveModuleFault>(transfer::move(captured)));
                lease::access::make_rw(payload.contributions)
                    .assign(std::get<PassiveContributions>(transfer::move(captured)));
            }

            if (fresh->pending_snapshot_retirements()) {
                auto prepared = passive_plan_->prepare_snapshot_cleanup(&*fresh);
                if (std::holds_alternative<PassiveModuleFault>(prepared))
                    return fault(DialogueCode::module_state,
                                 std::get<PassiveModuleFault>(transfer::move(prepared)));
                auto result = std::get<PassiveSnapshotCleanupCandidate>(transfer::move(prepared));
                cleaned.reset(result.modules.release());
                payload.cleanup.emplace(transfer::move(result).plan);
            }
            return payload;
        }
    };
    DialogueStep reset(DialogueResetInput input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_ || turn_ || compact_ || handoff_ || reset_candidate_ || cleanup_candidate_)
            return fault(DialogueCode::busy);
        if (!reset_offer_ || reset_offer_->offer.ticket != input.offer ||
            reset_offer_->offer.clear_personal != input.clear_personal)
            return fault(DialogueCode::advice_required);
        auto permit = std::exchange(reset_offer_, {}).value();

        if (permit.expires <= std::chrono::steady_clock::now())
            return fault(DialogueCode::stale);
        auto current = journal_->view();
        auto observed = epoch();
        auto* epoch_value = std::get_if<pr::EpochObservation>(&observed);
        if (current.code != MemoryCheckpointCode::ok || current.sequence != permit.offer.sequence ||
            !epoch_value || !permit.epoch.same(epoch_value))
            return fault(DialogueCode::stale);
        if (!valid_identity(input.operation) || !valid_identity(input.timezone) ||
            input.operation.size() > 256)
            return fault(DialogueCode::invalid);
        // Ordinary /reset replaces the epoch while keeping the profile. Do not
        // retire the only proof of a durable profile update before SQLite promotes it.
        if (!input.clear_personal && pending_personal_ && pending_personal_->durable &&
            !reconcile_pending_personal())
            return fault(DialogueCode::storage);
        advice_.reset();
        if (!permit.offer.sequence) {
            // Authenticated absence is already a fresh complete graph.
            if (!epoch_value->cold())
                return fault(DialogueCode::invariant);
            if (!input.clear_personal)
                return DialogueResetReport{true, false, true, 0};
            if (!clear_personal_semantics())
                return DialogueResetReport{false, false, true, 0, fault(DialogueCode::storage),
                                           {},    {},    false};
            return DialogueResetReport{true, false, true, 0, {}, {}, {}, true};
        }
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        if (!passive_plan_ || !passive_modules_)
            return fault(DialogueCode::invariant);
        auto plan = memory_->read()->logical_cut({});
        if (std::holds_alternative<h::TableOutcome>(plan))
            return history_fault(std::get<h::TableOutcome>(transfer::move(plan)));
        ResetWorkspace staged;
        auto prepared = staged.prepare(passive_plan_.get(), passive_modules_.get(),
                                       std::get<h::LogicalResultCut>(transfer::move(plan)));
        if (std::holds_alternative<DialogueFault>(prepared))
            return std::get<DialogueFault>(transfer::move(prepared));
        auto payload = std::get<ResetPayload>(transfer::move(prepared));
        auto contributions = std::exchange(payload.contributions, {});
        auto proof = std::exchange(payload.proof, {});
        auto snapshot_proof = std::exchange(payload.snapshot_proof, {});
        auto offered = memory_->write->reset(
            journal_.get(), std::exchange(input.operation, {}), std::exchange(input.timezone, {}),
            transfer::move(contributions), transfer::move(proof), transfer::move(snapshot_proof),
            transfer::move(payload).cleanup);
        auto submitted = storage_operation<E::Reset>(DialogueOperation::reset_commit, offered);
        if (std::holds_alternative<DialogueFault>(submitted))
            return std::get<DialogueFault>(transfer::move(submitted));
        reset_candidate_.reset(staged.fresh.release());
        cleanup_candidate_.reset(staged.cleaned.release());
        reset_clear_personal_ = input.clear_personal;
        return std::get<DialogueWait>(transfer::move(submitted));
    }
    DialogueStep reset_joined(MemoryResetJoin joined) {
        if (!reset_candidate_)
            return fault(DialogueCode::invariant);
        bool clear_personal = std::exchange(reset_clear_personal_, false);
        DialogueResetReport report;
        if (joined.receipt)
            report.storage.emplace(std::exchange(joined.receipt, {}).value());
        if (report.storage && report.storage->saved && report.storage->saved->failure.ok() &&
            report.storage->saved->changed)
            report.checkpoint.emplace(report.storage->saved->sequence);
        if (joined.transport.ok() && joined.replacement && report.checkpoint) {
            // Storage has positively authenticated the successor. Publish both
            // owning values in the same resident callback, with no reentry.
            memory_.emplace(WorkingHistory(std::exchange(joined.replacement, {})));
            passive_modules_.reset(reset_candidate_.release());
            report.published = true;
            report.ready = report.storage->phase == p::ResetCommitMachine::State::Done &&
                           report.storage->reconciled && report.storage->reconciled->complete() &&
                           joined.cleanup.ok();
            if (report.ready && bool(cleanup_candidate_) != bool(report.storage->cleanup))
                report.ready = false;
            if (report.ready && cleanup_candidate_) {
                passive_modules_.reset(cleanup_candidate_.release());
                report.checkpoint.emplace(report.storage->cleanup->journal.sequence);
            }
            report.pending_snapshot_retirements = passive_modules_->pending_snapshot_retirements();
            if (report.ready && clear_personal) {
                if (clear_personal_semantics())
                    report.personal_cleared = true;
                else {
                    report.ready = false;
                    report.failure.emplace(fault(DialogueCode::storage));
                }
            }
        }
        reset_candidate_.reset();
        cleanup_candidate_.reset();
        if (!report.ready && !report.failure) {
            auto failure = joined.transport.ok() ? joined.cleanup : joined.transport;
            report.failure.emplace(failure.ok() ? fault(DialogueCode::storage)
                                                : fault(DialogueCode::storage, failure));
        }
        if (!(report.ready ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Fault>()))
            return fault(DialogueCode::invariant);
        return report;
    }
    DialogueStep compact(DialogueCompactInput input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_ || turn_ || compact_)
            return fault(DialogueCode::busy);
        reset_offer_.reset();
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        if (!settings_bound_ || !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (!valid_identity(input.run) || input.run.size() > 256 ||
            !valid_identity(input.timestamp) || !valid_identity(input.timezone) ||
            !input.timeout_ms || !input.limits.catalogue_owned || input.limits.verify)
            return fault(DialogueCode::invalid);
        if (input.hot_compact && (input.hot_compact->key.anchor.catalogue != input.generation ||
                                  input.hot_compact->key.anchor.scope != "pal:resident" ||
                                  !std::isfinite(input.hot_compact->expires_at)))
            return fault(DialogueCode::invalid);
        auto source = capture_compact(input.next_authors, input.hot_compact.has_value());
        if (std::holds_alternative<DialogueFault>(source))
            return std::get<DialogueFault>(transfer::move(source));
        auto captured = std::get<pr::CompactProjection>(transfer::move(source));
        if (input.hot_compact &&
            (!captured.source_pin.value || captured.source_pin.value->turns.empty() ||
             captured.source_pin.value->turns.back().turn_id != input.hot_compact->key.turn))
            return fault(DialogueCode::stale);
        return start_compact(transfer::move(input), transfer::move(captured));
    }
    DialogueHotCancel cancel_hot_compact(m::budget::PaidHotCompact permit) {
        if (!on_owner())
            return DialogueHotCancel::wrong_owner;
        if (!compact_ || compact_->input.hot_compact != permit)
            return DialogueHotCancel::stale;
        auto phase = phase_.state();
        // No cancellation may interrupt an admitted archive/checkpoint install.
        if (phase != S::CompactBinding && phase != S::CompactPreparing &&
            phase != S::CompactOpening && phase != S::CompactObserving &&
            phase != S::CompactJoining)
            return DialogueHotCancel::too_late;
        compact_->report.cancelled = true;
        return DialogueHotCancel::accepted;
    }
    DialogueStep keep_active(DialogueCompactReport report) {
        if (!available_ticket() || !phase_.dispatch<E::KeepActive>())
            return fail_before_stream(fault(DialogueCode::invariant));
        turn_->projection.reset();
        DialogueTicket ticket{session_, next_++, DialogueOperation::preflight};
        turn_->completion.emplace(ticket);
        return DialogueActiveCompact{transfer::move(report), DialogueOpened{ticket}};
    }
    DialogueStep refuse_active_compact(DialogueTicket ticket, DialogueFault error) {
        if (!on_owner() || !exact_completion(ticket, S::NeedsCompact))
            return fault(DialogueCode::stale);
        turn_->completion.reset();
        if (turn_->optional_compact && !turn_->stop && !turn_->report.cleanup) {
            DialogueCompactReport report;
            report.ready = true;
            report.failure.emplace(transfer::move(error));
            return keep_active(transfer::move(report));
        }
        return fail_before_stream(transfer::move(error));
    }
    DialogueStep abandon_active_compact(DialogueTicket ticket) {
        if (!on_owner() || !exact_completion(ticket, S::NeedsCompact) || !turn_->stop)
            return fault(DialogueCode::stale);
        turn_->completion.reset();
        return request_close();
    }
    DialogueStep compact_active(DialogueTicket ticket, DialogueCompactInput input) {
        if (input.hot_compact)
            return refuse_active_compact(ticket, fault(DialogueCode::invalid));
        if (!on_owner() || !exact_completion(ticket, S::NeedsCompact))
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        if (turn->stop)
            return abandon_active_compact(ticket);
        if (side_.busy() || side_.faulted() || input.generation != turn->input.policy.generation ||
            !input.next_authors || !valid_identity(input.run) || input.run.size() > 256 ||
            !valid_identity(input.timestamp) || !valid_identity(input.timezone) ||
            !input.timeout_ms)
            return refuse_active_compact(ticket, fault(DialogueCode::invalid));
        auto captured = memory_->write->active_projection(input.next_authors, turn);
        if (std::holds_alternative<h::TableOutcome>(captured))
            return refuse_active_compact(
                ticket, history_fault(std::get<h::TableOutcome>(transfer::move(captured))));
        if (std::holds_alternative<pr::EpochFailure>(captured))
            return refuse_active_compact(
                ticket,
                fault(DialogueCode::prompt, std::get<pr::EpochFailure>(transfer::move(captured))));
        auto step = start_compact(transfer::move(input),
                                  std::get<pr::CompactProjection>(transfer::move(captured)));
        if (std::holds_alternative<DialogueFault>(step))
            return refuse_active_compact(ticket, std::get<DialogueFault>(transfer::move(step)));
        turn->completion.reset();
        return step;
    }
    DialogueStep start_compact(DialogueCompactInput input, pr::CompactProjection source) {
        if (!passive_modules_)
            return fault(DialogueCode::invariant);
        if (auto error = bind_turn_captures())
            return *transfer::move(error);
        // A strong ownership refusal is known locally. Do not spend a model
        // request and stage an archive which cannot legally retire its source.
        // An intra-record cut has only unsampled input on its right. All
        // logical results and snapshots of that record belong to the source.
        const auto result_cut = source.source_pin.value->turns.size();
        auto plan = memory_->read()->logical_cut(result_cut);
        if (std::holds_alternative<h::TableOutcome>(plan))
            return history_fault(std::get<h::TableOutcome>(transfer::move(plan)));
        std::optional<PassiveRetirementCandidate> retirement;
        auto cut = std::get<h::LogicalResultCut>(transfer::move(plan));
        std::set<std::string> available;
        if (passive_modules_->has_snapshot_records()) {
            if (!passive_plan_)
                return fault(DialogueCode::invariant);
            auto facts = memory_->read()->snapshot_cut(result_cut);
            if (std::holds_alternative<h::TableOutcome>(facts))
                return history_fault(std::get<h::TableOutcome>(transfer::move(facts)));
            auto const* pin = &*source.source_pin.value;
            if (!pin->compact_reference_messages)
                return fault(DialogueCode::reference_owner);
            if (!pin->compact_reference_messages->empty()) {
                std::set<std::string_view> visible(source.source.ids.begin(),
                                                   source.source.ids.end());
                for (auto position : *pin->compact_reference_messages) {
                    auto const* msg = pin->turns[position.turn].messages.at(position.message);
                    if (!visible.contains(msg->message_id) &&
                        !(msg->semantic_kind == "runtime_context_summary" &&
                          visible.contains("continuity:" + msg->message_id)))
                        continue;
                    auto refs = h::tool_reference_facts("compact-source", std::array{msg});
                    auto* row = std::get_if<h::ToolReferencePin>(&refs);
                    if (!row || !row->value || row->value->legacy)
                        return fault(DialogueCode::reference_owner);
                    for (auto ref = row->value->refs.cbegin(); ref != row->value->refs.cend();
                         ++ref)
                        available.insert(ref->snapshot_id);
                }
            }
            auto prepared = passive_plan_->prepare_snapshot_compact(
                &*passive_modules_, transfer::move(cut),
                std::get<SnapshotCompactCut>(transfer::move(facts)));
            if (std::holds_alternative<PassiveModuleFault>(prepared))
                return fault(DialogueCode::module_state,
                             std::get<PassiveModuleFault>(transfer::move(prepared)));
            retirement.emplace(std::get<PassiveRetirementCandidate>(transfer::move(prepared)));
        } else if (!cut.before.empty()) {
            if (!passive_plan_ || !passive_modules_)
                return fault(DialogueCode::invariant);
            auto prepared =
                passive_plan_->prepare_result_retirement(&*passive_modules_, transfer::move(cut));
            if (std::holds_alternative<PassiveModuleFault>(prepared))
                return fault(DialogueCode::module_state,
                             std::get<PassiveModuleFault>(transfer::move(prepared)));
            retirement.emplace(std::get<PassiveRetirementCandidate>(transfer::move(prepared)));
        }
        auto references =
            memory_->read()->admit_retirement(result_cut, retirement ? &*retirement : nullptr);
        if (references.code != MemoryCheckpointCode::ok)
            return fault(DialogueCode::storage, transfer::move(references));
        input.policy.level.reset();
        input.policy.selection = ir::ThinkingSelection::configured;
        input.policy.configured.status = m::policy::Configured::unresolved;
        input.policy.configured.level.reset();
        auto operation = model_operation<E::BindCompact>(
            DialogueOperation::compact_binding,
            m::ModelControlInput(m::HostCatalogueRouteQuery{input.generation, {}, false}));
        if (std::holds_alternative<DialogueFault>(operation))
            return std::get<DialogueFault>(transfer::move(operation));
        advice_.reset();
        auto id = input.run;
        const bool debug = source.active_tail && turn_ ? turn_->prompt_debug : prompt_debug_;
        compact_.emplace(CompactCurrent{transfer::move(input),
                                        {transfer::move(id)},
                                        transfer::move(source),
                                        transfer::move(available)});
        compact_->prompt_debug = debug;
        if (retirement)
            compact_->retirement.emplace(transfer::move(retirement).value());
        return std::get<DialogueWait>(transfer::move(operation));
    }
    [[nodiscard]] bool side_available() const noexcept {
        auto phase = phase_.state();
        return model_ && memory_ && !paid_cancel_ && !side_.faulted() &&
               (phase == S::Ready || phase == S::OpenedRecord || phase == S::SavingOpening ||
                phase == S::OpeningSettled || phase == S::Preparing || phase == S::CountOpening ||
                phase == S::CountObserving || phase == S::CountJoining || phase == S::Prepared ||
                phase == S::Opening || phase == S::Observing || phase == S::Joining ||
                phase == S::Draft || phase == S::ToolBatch || phase == S::ClosingRecord ||
                phase == S::SealingRound || phase == S::RoundSettled || phase == S::RoundQueued ||
                phase == S::Saving);
    }
    static bool valid_text_input(DialogueInput const* input) {
        if (input->observation_capture && input->source != DialogueSource::observation)
            return false;
        if (input->source == DialogueSource::observation &&
            (input->transient || input->human_body || input->text.empty() ||
             !input->handoffs.empty() || input->turn != input->message))
            return false;
        const bool valid_tools =
            input->tools_enabled
                ? ((!input->transient || bool(input->frozen_tools)) &&
                   (input->surface.policy.tool_choice == "auto" ||
                    input->surface.policy.tool_choice == "none") &&
                   (!input->frozen_tools || input->frozen_tools->unique_names))
                : (input->surface.policy.tool_choice == "none" && !input->frozen_tools);
        return valid_identity(input->turn) && valid_identity(input->message) &&
               valid_identity(input->response_id) && ir::valid_utf8(input->text) &&
               (!input->human_body || (!input->transient && input->text.empty() &&
                                       input->human_body->code() != h::HumanBodyCode::invalid)) &&
               ir::valid_utf8(input->timestamp) && input->timeout_ms && valid_tools &&
               input->surface.suffix.empty() && input->surface.request_instructions.empty() &&
               !input->policy.persist && text_contributions(input->contributions);
    }
    DialogueStep side_result(SideStep result) {
        if (result.cache)
            observe_cache(std::exchange(result.cache, {}).value());
        if (result.accounting) {
            auto* turn = std::get_if<DialogueTurn>(&result.value);
            if (!turn)
                return fault(DialogueCode::invariant);
            observe_accounting(&*turn, std::exchange(result.accounting, {}).value());
            if (turn->failure)
                lease::access::make_rw(turn->response).assign({});
        }
        return transfer::move(result).value;
    }
    DialogueStep capture_text_endpoint(m::HostTextEndpointQuery query) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (phase_.state() != S::Ready || pending_ || turn_ || paid_cancel_ || side_.busy() ||
            side_.faulted())
            return fault(DialogueCode::busy);
        if (!settings_bound_ || !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (query.preferred && !valid_identity(*query.preferred))
            return fault(DialogueCode::invalid);
        // A plugin observation does not supersede pending human switch/reset advice.
        auto operation = model_operation<E::Control>(DialogueOperation::control,
                                                     m::ModelControlInput(transfer::move(query)));
        if (std::holds_alternative<DialogueFault>(operation))
            return std::get<DialogueFault>(transfer::move(operation));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep isolated_text(IsolatedText input, TextOperation operation) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!side_available() || side_.busy())
            return fault(DialogueCode::busy);
        if (!settings_bound_ || !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if ((operation != TextOperation::measure && operation != TextOperation::generate) ||
            !valid_identity(input.id) || !valid_identity(input.scope) ||
            input.scope == "pal:resident" || !valid_identity(input.binding.endpoint) ||
            !valid_identity(input.binding.digest) || !input.binding.owner ||
            !input.binding.generation || !input.timeout_ms || !input.output ||
            !valid_identity(input.system) || input.user.empty() || !ir::valid_utf8(input.user))
            return fault(DialogueCode::invalid);
        m::HostGenerationPolicyQuery policy{std::exchange(input.binding.endpoint, {}),
                                            std::exchange(input.binding.digest, {}),
                                            input.binding.generation,
                                            {input.output,
                                             input.effort,
                                             {},
                                             {},
                                             ir::ThinkingSelection::configured,
                                             {m::policy::Configured::unresolved, {}}},
                                            {},
                                            false,
                                            {}};
        auto captured = pr::TransientProjection::isolated(
            std::exchange(input.scope, {}), std::exchange(input.system, {}),
            std::exchange(input.user, {}), input.binding.owner, transfer::move(policy),
            {0, 0, 0, 16, 0, 0, false, false, false, true});
        if (std::holds_alternative<h::TableOutcome>(captured))
            return history_fault(std::get<h::TableOutcome>(transfer::move(captured)));
        if (std::holds_alternative<pr::EpochFailure>(captured))
            return fault(DialogueCode::prompt,
                         std::get<pr::EpochFailure>(transfer::move(captured)));
        auto response = input.id + ":answer";
        return side_result(side_.begin(
            &*model_, std::get<pr::TransientProjection>(transfer::move(captured)),
            std::exchange(input.id, {}), transfer::move(response), input.timeout_ms, false, false,
            m::HumanGenerateKind::isolated_text, operation == TextOperation::measure));
    }
    DialogueStep begin_side(DialogueInput input) {
        if (!side_available() || side_.busy())
            return fault(DialogueCode::busy);
        if (!settings_bound_ || !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (!valid_text_input(&input))
            return fault(DialogueCode::invalid);
        reset_offer_.reset();
        advice_.reset();
        input.surface.model_hint.reset();
        input.surface.logical_scope_id.assign("btw:" + input.turn);
        input.policy.request.level.reset();
        input.policy.request.selection = ir::ThinkingSelection::configured;
        input.policy.request.configured.status = m::policy::Configured::unresolved;
        input.policy.request.configured.level.reset();
        load_personal_if_ready();
        if (input.epoch.cold() && personal_)
            personal_semantics::add_author(&input.contributions, &*personal_);
        auto turn_id = std::exchange(input.turn, {});
        auto response_id = std::exchange(input.response_id, {});
        const auto timeout = input.timeout_ms;
        const auto stream = input.stream;
        auto captured = memory_->write->side_projection(
            transfer::move(input),
            turn_ && !turn_->report.memory_closed ? turn_->side_round_prefix : ir::ActiveInput{});
        if (std::holds_alternative<h::TableOutcome>(captured))
            return history_fault(std::get<h::TableOutcome>(transfer::move(captured)));
        if (std::holds_alternative<pr::EpochFailure>(captured))
            return fault(DialogueCode::prompt,
                         std::get<pr::EpochFailure>(transfer::move(captured)));
        return side_result(
            side_.begin(&*model_, std::get<pr::TransientProjection>(transfer::move(captured)),
                        transfer::move(turn_id), transfer::move(response_id), timeout, stream,
                        prompt_debug_, m::HumanGenerateKind::side_question, false));
    }
    std::optional<bool> prompt_log(std::optional<bool> setting) {
        if (!on_owner() || phase_.state() != S::Ready || pending_ || paid_cancel_ || turn_ ||
            side_.busy())
            return {};
        if (setting)
            prompt_debug_ = *setting;
        return prompt_debug_;
    }
    DialogueStep resume_side(DialogueTicket ticket, std::vector<ir::AuthoredToolResult> results,
                             bool cancel) {
        if (!on_owner() || !model_)
            return fault(DialogueCode::wrong_owner);
        return side_result(side_.resume(&*model_, ticket, transfer::move(results), cancel));
    }
    DialogueStep begin(DialogueInput input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (phase_.state() == S::Faulted && terminal_storage_fault_)
            return *terminal_storage_fault_;
        if (input.transient)
            return begin_side(transfer::move(input));
        if (side_.faulted() || phase_.state() != S::Ready || pending_ || paid_cancel_ || turn_)
            return fault(DialogueCode::busy);
        reset_offer_.reset();
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        if (settings_bound_ && !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (!valid_text_input(&input))
            return fault(DialogueCode::invalid);
        if (input.human_body &&
            input.human_body->code() == h::HumanBodyCode::requires_artifact_exposure)
            return history_fault(
                {h::TableCode::unsupported, "native human body requires artifact exposure"});
        auto actual = epoch();
        if (std::holds_alternative<DialogueFault>(actual))
            return std::get<DialogueFault>(transfer::move(actual));
        if (!input.epoch.same(&std::get<pr::EpochObservation>(actual)))
            return fault(DialogueCode::stale);
        if (!phase_.dispatch<E::Begin>())
            return fault(DialogueCode::invariant);
        advice_.reset();
        input.surface.model_hint.reset();
        if (settings_bound_) {
            // Effective effort is resolved by the actual selected endpoint's
            // native settings/strategy owner, not by a caller's stale snapshot.
            input.policy.request.level.reset();
            input.policy.request.selection = ir::ThinkingSelection::configured;
            input.policy.request.configured.status = m::policy::Configured::unresolved;
            input.policy.request.configured.level.reset();
        }
        auto id = input.turn;
        turn_.emplace(Current{transfer::move(input), {transfer::move(id)}});
        turn_->prompt_debug = prompt_debug_;
        auto* turn = &*turn_;
        auto opening = memory_->write->publish_opening(
            turn, settings_bound_ && effort_route_ ? &*effort_route_ : nullptr, &observed_effort_);
        if (!opening.outcome)
            return fail_before_stream(history_fault(opening.outcome));
        collect_observation(&turn->captures, std::exchange(turn->input.observation_capture, {}));
        turn->record = true;
        turn->report.history_opened = true;
        turn->active.value = opening.token.value;
        if (!passive_modules_)
            return fail_before_stream(fault(DialogueCode::invariant));
        if (auto error = passive_modules_->record_user(turn->input.turn))
            return fail_before_stream(fault(DialogueCode::module_state, *transfer::move(error)));
        if (!available_ticket())
            return fail_before_stream(fault(DialogueCode::exhausted));
        if (!phase_.dispatch<E::RecordOpened>())
            return fail_before_stream(fault(DialogueCode::invariant));
        DialogueTicket ticket{session_, next_++, DialogueOperation::preflight};
        turn->completion.emplace(ticket);
        return DialogueOpened{ticket};
    }
    DialogueStep checkpoint_opening(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::OpenedRecord))
            return fault(DialogueCode::stale);
        // Reserve both the actual storage wait and its successor opening receipt.
        if (!available_ticket() || next_ >= std::numeric_limits<std::uint64_t>::max() - 1)
            return fault(DialogueCode::exhausted);
        turn_->completion.reset();
        auto operation =
            begin_point_save<E::SaveOpening>(DialogueOperation::save_opening, "admission");
        if (std::holds_alternative<DialogueFault>(operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return opening_point<E::OpeningSaveRefused>(
                std::get<DialogueFault>(transfer::move(operation)));
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep preflight(DialogueTicket ticket, bool finalization, bool manual_compact,
                           std::uint64_t pending_input_tokens) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        const bool next_round = (exact_completion(ticket, S::RoundSettled) ||
                                 exact_completion(ticket, S::RoundQueued)) &&
                                turn_->batch_round;
        const bool re_measure = exact_preparation(ticket);
        if (!exact_completion(ticket, S::OpenedRecord) &&
            !exact_completion(ticket, S::OpeningSettled) && !next_round && !re_measure)
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        turn->pending_input_tokens = pending_input_tokens;
        turn->manual_compact = manual_compact;
        turn->optional_compact = false;
        if (re_measure) {
            turn->ready.reset();
            turn->projection.reset();
            if (turn->stop || turn->report.cleanup)
                return request_close();
        } else {
            turn->completion.reset();
            if (next_round) {
                if (!phase_.dispatch<E::NextRound>())
                    return fail_before_stream(fault(DialogueCode::invariant));
                ++turn->round;
                turn->batch_round = false;
                turn->expected_calls.clear();
                turn->recorded_calls = 0;
                turn->tool_contexts.clear();
                lease::access::make_rw(turn->staged).assign({});
                lease::access::make_rw(turn->accepted).assign({});
                turn->report.extent = m::Extent::not_submitted;
                turn->report.joined.reset();
                turn->report.history_accepted = false;
            }
            if (turn->stop || turn->report.cleanup)
                return request_close();
            if (!phase_.dispatch<E::PrepareRecord>())
                return fail_before_stream(fault(DialogueCode::invariant));
        }
        turn->finalization_only |= finalization;
        if (!re_measure && turn->round == 0) {
            if (!passive_modules_)
                return fail_before_stream(fault(DialogueCode::invariant));
            auto observed = PassivePrompt::observe(&*passive_modules_);
            if (std::holds_alternative<PassiveModuleFault>(observed))
                return fail_before_stream(
                    fault(DialogueCode::module_state,
                          std::get<PassiveModuleFault>(transfer::move(observed))));
            load_personal_if_ready();
            auto prepared = memory_->write->publish_epoch(
                turn, std::get<PassivePrompt>(transfer::move(observed)),
                personal_ ? &*personal_ : nullptr);
            if (std::holds_alternative<pr::EpochFailure>(prepared))
                return fail_before_stream(fault(
                    DialogueCode::prompt, std::get<pr::EpochFailure>(transfer::move(prepared))));
            auto prompt = std::get<pr::EpochPrepared>(transfer::move(prepared));
            turn->active.value = prompt.mutation.token.value;
            turn->base_instructions.assign(transfer::move(prompt).reminder);
        }
        turn->input.surface.request_instructions.assign(turn->base_instructions);
        if (turn->finalization_only) {
            ir::Message directive{};
            directive.role = ir::Role::user;
            directive.message_id.assign(turn->input.turn + "-finalization");
            directive.state = ir::State::complete;
            directive.semantic_kind.assign("runtime_context");
            directive.prompt_region = ir::Region::active_dynamic;
            directive.parts.emplace_back(ir::Text{finalization_directive_text});
            auto encoded = ir::encode_message(&directive);
            if (std::holds_alternative<ir::Error>(encoded))
                return fail_before_stream(fault(DialogueCode::prompt));
            turn->input.surface.suffix.assign(
                ir::Json::array({std::get<ir::Json>(transfer::move(encoded))}).dump());
        } else {
            turn->input.surface.suffix.clear();
        }
        return schedule_measure();
    }
    DialogueStep submit(DialogueTicket ticket) {
        return submit_ready(ticket);
    }
    DialogueStep accept(DialogueTicket ticket, bool finalization, std::string fallback_reply) {
        return accept_ready(ticket, finalization, transfer::move(fallback_reply));
    }
    DialogueStep transform(DialogueTicket ticket, std::string call_id, ToolTransform input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::ToolBatch))
            return fault(DialogueCode::stale);
        auto* turn = &*turn_;
        if (turn->transformed == ticket)
            return fault(DialogueCode::stale);
        if (!turn->batch_round || turn->recorded_calls >= turn->expected_calls.size() ||
            turn->expected_calls[turn->recorded_calls].call_id != call_id ||
            !input.policy.valid() || input.instruction.empty() || input.source.empty())
            return fault(DialogueCode::invalid);
        if (!side_available() || side_.busy())
            return fault(DialogueCode::busy);
        turn->transformed.emplace(ticket);
        auto scope =
            "transform:" + std::to_string(ticket.session) + ":" + std::to_string(ticket.sequence);
        auto captured = pr::TransientProjection::transform(
            scope, std::exchange(input.instruction, {}), std::exchange(input.source, {}),
            input.policy.output_tokens, input.policy.temperature, turn->input.policy,
            turn->input.limits);
        if (std::holds_alternative<h::TableOutcome>(captured))
            return history_fault(std::get<h::TableOutcome>(transfer::move(captured)));
        if (std::holds_alternative<pr::EpochFailure>(captured))
            return fault(DialogueCode::prompt,
                         std::get<pr::EpochFailure>(transfer::move(captured)));
        return side_result(side_.begin(&*model_,
                                       std::get<pr::TransientProjection>(transfer::move(captured)),
                                       scope, scope + ":answer", turn->input.timeout_ms, false,
                                       false, m::HumanGenerateKind::tool_transform, false));
    }
    channel::ToolEcho tool_echo(DialogueToolRecorded receipt, std::string_view call_id,
                                std::string_view tag, std::uint64_t round,
                                std::uint64_t activity_id, std::string_view alias) const {
        if (!on_owner() || !exact_completion(receipt.ticket, S::ToolBatch) ||
            receipt.ticket.operation != DialogueOperation::record_tool)
            return {channel::EchoCode::stale};
        return memory_->read()->tool_echo(&*turn_, receipt.position, call_id, tag, round,
                                          activity_id, alias);
    }
    DialogueStep record_tool_result(DialogueTicket ticket, std::string call_id,
                                    ir::AuthoredToolResult result, std::string timestamp,
                                    std::function<bool()> commit_delivery,
                                    std::optional<h::ToolSuccessHint> hint,
                                    std::vector<h::ToolContextBody> contexts) {
        auto error = publish_tool_ready(ticket, transfer::move(call_id), transfer::move(result),
                                        transfer::move(timestamp), bool(commit_delivery),
                                        transfer::move(hint), transfer::move(contexts));
        if (error)
            return *transfer::move(error);
        return finish_tool_ready(ticket, !commit_delivery || commit_delivery());
    }
    std::optional<DialogueFault> publish_tool_result(DialogueTicket ticket, std::string id,
                                                     ir::AuthoredToolResult result,
                                                     std::string stamp, bool commit,
                                                     std::optional<h::ToolSuccessHint> hint,
                                                     std::vector<h::ToolContextBody> contexts) {
        return publish_tool_ready(ticket, transfer::move(id), transfer::move(result),
                                  transfer::move(stamp), commit, transfer::move(hint),
                                  transfer::move(contexts));
    }
    DialogueStep finish_tool_result(DialogueTicket ticket, bool committed) {
        return finish_tool_ready(ticket, committed);
    }
    DialogueStep abort_batch(DialogueTicket ticket) {
        return abort_batch_ready(ticket);
    }
    DialogueStep seal_round(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        const bool answer_ready = exact_completion(ticket, S::ClosingRecord) && !turn_->batch_round;
        const bool batch_ready = exact_completion(ticket, S::ToolBatch) && turn_->batch_round &&
                                 turn_->recorded_calls == turn_->expected_calls.size();
        if (!answer_ready && !batch_ready)
            return fault(DialogueCode::stale);
        // Failed/cancelled rounds have no accepted answer or complete batch to seal.
        if (!turn_->accepted || !turn_->report.history_accepted)
            return fault(DialogueCode::invalid);
        if (!available_ticket() || next_ >= std::numeric_limits<std::uint64_t>::max() - 1)
            return fault(DialogueCode::exhausted);
        turn_->completion.reset();
        if (batch_ready) {
            auto modules = capture_checkpoint_modules();
            if (std::holds_alternative<DialogueFault>(modules))
                return round_point<E::RoundSaveRefused>(
                    std::get<DialogueFault>(transfer::move(modules)));
            auto captured = std::get<PassiveCheckpointCapture>(transfer::move(modules));
            auto receipt = memory_->write->save_round(journal_.get(), transfer::move(captured));
            if (receipt.code == MemoryCheckpointCode::ok && receipt.queued)
                return round_point<E::QueueRound>(DialogueRoundQueued{});
            if (receipt.code != MemoryCheckpointCode::ok)
                return round_point<E::RoundSaveRefused>(fault(DialogueCode::storage, receipt));
        }
        auto operation = begin_point_save<E::SaveRound>(DialogueOperation::save_round, "round");
        if (std::holds_alternative<DialogueFault>(operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return round_point<E::RoundSaveRefused>(
                std::get<DialogueFault>(transfer::move(operation)));
        }
        return std::get<DialogueWait>(transfer::move(operation));
    }
    bool observe_reply_debug(DialogueTicket ticket, m::PromptDebugCode code) noexcept {
        if (!on_owner() || !exact_completion(ticket, S::RoundSettled) || !turn_->prompt_debug ||
            code == m::PromptDebugCode::not_requested)
            return false;
        if (m::prompt_debug_failed(code) && !m::prompt_debug_failed(turn_->report.debug_failure))
            turn_->report.debug_failure = code;
        return true;
    }
    DialogueStep close_turn(DialogueTicket ticket, std::optional<DialogueCloseIntent> intent) {
        return settle_ready(ticket, intent);
    }
    std::variant<DialogueClarified, DialogueFault>
    clarify(DialogueTicket ticket, std::vector<DialogueClarification> values,
            std::string timestamp) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        const bool round_settled = (exact_completion(ticket, S::RoundSettled) ||
                                    exact_completion(ticket, S::RoundQueued)) &&
                                   turn_->batch_round;
        if (!exact(ticket) && !exact_preparation(ticket) &&
            !exact_completion(ticket, S::OpenedRecord) &&
            !exact_completion(ticket, S::OpeningSettled) && !round_settled)
            return fault(DialogueCode::stale);
        if ((phase_.state() != S::OpenedRecord && phase_.state() != S::OpeningSettled &&
             phase_.state() != S::Preparing && phase_.state() != S::CountOpening &&
             phase_.state() != S::CountObserving && phase_.state() != S::CountJoining &&
             phase_.state() != S::Prepared && !round_settled) ||
            !turn_ || turn_->stop)
            return fault(DialogueCode::busy);
        if (values.empty() || values.size() > 64 || !ir::valid_utf8(timestamp))
            return fault(DialogueCode::invalid);
        const bool at_fence = round_settled || (exact_preparation(ticket) && turn_->round != 0);
        h::InterjectionAppend input{{}, at_fence, transfer::move(timestamp), turn_->input.turn};
        input.members.reserve(values.size());
        std::optional<h::ContextAppend> observation;
        for (auto value = values.begin(); value != values.end(); ++value) {
            if (!valid_identity(value->message) || !ir::valid_utf8(value->text) ||
                !ir::valid_utf8(value->timestamp))
                return fault(DialogueCode::invalid);
            if (value->observation) {
                if (!at_fence || values.size() != 1 || value->text.empty())
                    return fault(DialogueCode::invalid);
                auto payload = observation_payload(std::exchange(value->message, {}),
                                                   std::exchange(value->text, {}), &value->capture);
                observation.emplace(h::ContextAppend{h::ContextAppendKind::user,
                                                     {{payload.dump()}},
                                                     {},
                                                     {},
                                                     "null",
                                                     std::exchange(value->timestamp, {})});
            } else
                input.members.emplace_back(h::InterjectionMember{
                    h::IngressText{std::exchange(value->message, {}),
                                   std::exchange(value->text, {}), "{}", "user_request"},
                    std::exchange(value->timestamp, {})});
        }
        bool was_observation = observation.has_value();
        auto result =
            memory_->write->interject(&*turn_, transfer::move(input), transfer::move(observation));
        if (!result.outcome)
            return history_fault(result.outcome);
        if (result.changed) {
            if (was_observation)
                collect_observation(&turn_->captures, std::exchange(values.front().capture, {}));
            turn_->active.value = result.token.value;
            turn_->clarified = true;
        }
        return DialogueClarified{result.changed};
    }
    std::optional<DialogueFault> stop(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.owns(ticket))
            return side_.stop(ticket);
        if (!exact(ticket) && !exact_preparation(ticket) &&
            !exact_completion(ticket, S::OpenedRecord) &&
            !exact_completion(ticket, S::OpeningSettled) &&
            !exact_completion(ticket, S::NeedsCompact) && !exact_completion(ticket, S::Draft) &&
            !exact_completion(ticket, S::ClosingRecord) &&
            !exact_completion(ticket, S::RoundSettled) && !exact_completion(ticket, S::RoundQueued))
            return fault(DialogueCode::stale);
        auto phase = phase_.state();
        if (!turn_ ||
            (phase != S::OpenedRecord && phase != S::SavingOpening && phase != S::OpeningSettled &&
             phase != S::Preparing && phase != S::NeedsCompact && phase != S::CountOpening &&
             phase != S::CountObserving && phase != S::CountJoining && phase != S::Prepared &&
             phase != S::Opening && phase != S::Observing && phase != S::Joining &&
             phase != S::Draft))
            return fault(DialogueCode::busy);
        turn_->stop = true;
        return {};
    }
    DialogueStep paid_heartbeat(m::PaidHeartbeat input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ || turn_ ||
            paid_key_ || paid_cancel_)
            return fault(DialogueCode::busy);
        if (!model_ || !settings_bound_ || !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        auto key = input.key;
        auto operation =
            model_operation<E::Control>(DialogueOperation::paid_heartbeat, transfer::move(input));
        if (std::holds_alternative<DialogueFault>(operation))
            return std::get<DialogueFault>(transfer::move(operation));
        paid_key_.emplace(transfer::move(key));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    // Read-only side query during an admitted tool batch. It cannot advance
    // the dialogue phase, change selection or consume a human control ticket.
    m::ModelAsyncOpened begin_tool_capture(m::HostTextEndpointQuery query) {
        if (!on_owner())
            return {{m::PollCode::wrong_owner}};
        if (!model_ || phase_.state() != S::ToolBatch || !turn_ || pending_ || tool_capture_ ||
            !settings_observed_)
            return {{m::PollCode::busy}};
        if (query.preferred && !valid_identity(*query.preferred))
            return {{m::PollCode::refused}};
        auto opened = model_->begin_native_async(
            m::ModelAsyncInput(m::ModelControlInput(transfer::move(query))));
        if (opened.status)
            tool_capture_.emplace(opened.ticket);
        return opened;
    }
    ToolCaptureTaken take_tool_capture(m::ModelAsyncTicket ticket) {
        if (!on_owner())
            return {{m::PollCode::wrong_owner}};
        if (!model_ || !tool_capture_ || *tool_capture_ != ticket)
            return {{m::PollCode::stale}};
        auto taken = model_->take_native_async(ticket);
        if (!taken.status || !taken.value)
            return {taken.status, {}};
        tool_capture_.reset();
        auto* control = std::get_if<m::ModelControlResult>(&*taken.value);
        if (control)
            if (std::holds_alternative<m::HostTextEndpointReceipt>(*control))
                return {taken.status,
                        std::get<m::HostTextEndpointReceipt>(
                            std::get<m::ModelControlResult>(transfer::move(taken).value.value()))};
        return {{m::PollCode::refused}, {}};
    }
    m::ModelAsyncOpened begin_paid_cancel(m::PaidHeartbeatCancel input) {
        if (!on_owner())
            return {{m::PollCode::wrong_owner}};
        if (paid_cancel_)
            return {{m::PollCode::busy}};
        if (!model_ || !paid_key_ || *paid_key_ != input.key || !pending_ ||
            pending_->wait.ticket.operation != DialogueOperation::paid_heartbeat)
            return {{m::PollCode::stale}};
        auto opened = model_->begin_native_async(m::ModelAsyncInput(transfer::move(input)));
        if (opened.status)
            paid_cancel_.emplace(opened.ticket);
        return opened;
    }
    DialoguePaidCancelTaken take_paid_cancel(m::ModelAsyncTicket ticket) {
        if (!on_owner())
            return {{m::PollCode::wrong_owner}};
        if (!paid_cancel_ || *paid_cancel_ != ticket || !model_)
            return {{m::PollCode::stale}};
        auto taken = model_->take_native_async(ticket);
        if (!taken.status || !taken.value)
            return {taken.status};
        paid_cancel_.reset();
        if (std::holds_alternative<m::PaidHeartbeatCancelReceipt>(*taken.value))
            return {taken.status,
                    std::get<m::PaidHeartbeatCancelReceipt>(transfer::move(taken).value.value())};
        return {{m::PollCode::refused}};
    }
    DialogueStep control(DialogueControlInput input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ || turn_ ||
            paid_cancel_)
            return fault(DialogueCode::busy);
        if (std::holds_alternative<m::cache_configuration::Command>(input)) {
            if (!settings_bound_)
                return fault(DialogueCode::settings_unobserved);
            auto operation = model_operation<E::Control>(
                DialogueOperation::control,
                m::ModelControlInput(
                    std::get<m::cache_configuration::Command>(transfer::move(input))));
            if (std::holds_alternative<DialogueFault>(operation))
                return std::get<DialogueFault>(transfer::move(operation));
            return std::get<DialogueWait>(transfer::move(operation));
        }
        reset_offer_.reset();
        if (auto* confirm = std::get_if<DialogueConfirmSelection>(&input);
            confirm && advice_ && advice_->ticket == confirm->advice && advice_->handoff)
            return confirm_handoff(std::get<DialogueConfirmSelection>(transfer::move(input)));
        struct ControlPlan {
            m::ModelControlInput command;
            std::optional<SwitchIntent> proposal{};
        };
        auto translated = std::visit(
            [this](auto value) -> std::variant<ControlPlan, DialogueFault> {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, m::settings::Configure>) {
                    if (settings_bound_ || value.path.empty())
                        return fault(DialogueCode::invalid);
                    return ControlPlan{m::ModelControlInput(transfer::move(value))};
                } else if constexpr (std::is_same_v<T, m::HostCatalogueViewQuery> ||
                                     std::is_same_v<T, m::HostCatalogueRouteQuery>) {
                    return ControlPlan{m::ModelControlInput(transfer::move(value))};
                } else {
                    if (!settings_bound_)
                        return fault(DialogueCode::settings_unobserved);
                    if constexpr (std::is_same_v<T, m::HostCatalogueSettingsQuery>) {
                        return ControlPlan{m::ModelControlInput(transfer::move(value))};
                    } else {
                        if (!settings_observed_)
                            return fault(DialogueCode::settings_unobserved);
                        if constexpr (std::is_same_v<T, DialogueCatalogueRefreshRequest>) {
                            // The prior capture proved the current selection, including
                            // absence. An empty identity is not permission to select one.
                            return ControlPlan{m::ModelControlInput(m::HostCatalogueRefreshQuery{
                                transfer::move(value).candidate, observed_active_.value_or("")})};
                        } else if constexpr (std::is_same_v<T, DialogueConfirmSelection>) {
                            if (!advice_ || value.advice != advice_->ticket || advice_->handoff)
                                return fault(DialogueCode::advice_required);
                            if (!valid_identity(value.timestamp))
                                return fault(DialogueCode::invalid);
                            return ControlPlan{m::ModelControlInput(m::HostBoundSelectionCommit{
                                advice_->proposal, transfer::move(value).timestamp})};
                        } else if constexpr (std::is_same_v<T, DialogueSwitchRequest>) {
                            auto level = m::policy::level_index(value.level);
                            if (!level || !value.generation || !valid_identity(value.digest) ||
                                !valid_identity(value.endpoint) ||
                                value.surface.policy.tool_choice != "none" ||
                                !value.surface.logical_scope_id.empty() ||
                                !value.surface.request_instructions.empty() ||
                                !value.surface.suffix.empty() || value.limits.verify ||
                                !value.limits.catalogue_owned)
                                return fault(DialogueCode::invalid);
                            value.surface.model_hint.reset();
                            if (level)
                                value.policy.level.emplace(*level);
                            else
                                value.policy.level.reset();
                            value.policy.selection = ir::ThinkingSelection::configured;
                            value.policy.configured.status = m::policy::Configured::unresolved;
                            value.policy.configured.level.reset();
                            SwitchIntent intent{value, observed_active_};
                            m::HostGenerationPolicyQuery query{value.endpoint,
                                                               value.digest,
                                                               value.generation,
                                                               std::exchange(value.policy, {}),
                                                               {},
                                                               false,
                                                               ""};
                            auto captured = memory_->write->switch_projection(
                                transfer::move(query), transfer::move(value));
                            if (std::holds_alternative<h::TableOutcome>(captured))
                                return history_fault(
                                    std::get<h::TableOutcome>(transfer::move(captured)));
                            if (std::holds_alternative<pr::EpochFailure>(captured))
                                return fault(DialogueCode::prompt,
                                             std::get<pr::EpochFailure>(transfer::move(captured)));
                            return ControlPlan{
                                m::ModelControlInput(std::get<m::HostCatalogueSwitchQuery>(
                                    transfer::move(captured))),
                                transfer::move(intent)};
                        } else
                            return ControlPlan{m::ModelControlInput(transfer::move(value))};
                    }
                }
            },
            transfer::move(input));
        if (std::holds_alternative<DialogueFault>(translated))
            return std::get<DialogueFault>(transfer::move(translated));
        auto planned = std::get<ControlPlan>(transfer::move(translated));
        auto proposal = std::exchange(planned.proposal, {});
        auto operation = model_operation<E::Control>(DialogueOperation::control,
                                                     transfer::move(planned).command);
        if (std::holds_alternative<DialogueFault>(operation))
            return std::get<DialogueFault>(transfer::move(operation));
        // Any admitted control supersedes earlier advice. A refused queue
        // admission does not consume the prior human confirmation token.
        advice_.reset();
        if (proposal)
            pending_proposal_.emplace(transfer::move(proposal).value());
        else
            pending_proposal_.reset();
        return std::get<DialogueWait>(transfer::move(operation));
    }
    // This transaction originates only from the exact human confirmation
    // of a previously measured target. The old model stays selected
    // throughout portable compaction; only fresh post-commit advice may
    // grant the existing model-selection CAS.
    DialogueStep finish_handoff(bool healthy, std::optional<DialogueFault> error) {
        if (!handoff_ || pending_)
            return fault(DialogueCode::invariant);
        auto report = std::exchange(handoff_->report, {});
        if (error)
            report.failure.emplace(transfer::move(error).value());
        report.ready = healthy && settings_observed_;
        if (!(healthy ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Fault>()))
            return fault(DialogueCode::invariant);
        handoff_.reset();
        return report;
    }
    DialogueStep confirm_handoff(DialogueConfirmSelection confirmation) {
        if (!settings_bound_ || !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (!confirmation.handoff)
            return fault(DialogueCode::advice_required);
        if (!valid_identity(confirmation.timestamp) || !valid_identity(confirmation.handoff->run) ||
            confirmation.handoff->run.size() > 256 ||
            !valid_identity(confirmation.handoff->timezone) || !confirmation.handoff->timeout_ms ||
            !advice_->proposal.expected_active ||
            advice_->proposal.expected_active != observed_active_)
            return fault(DialogueCode::invalid);
        // Reobserve the actual durable selection before any model effect;
        // a stale external settings writer must not authorize old advice.
        auto operation = model_operation<E::CheckHandoff>(
            DialogueOperation::handoff_check,
            m::ModelControlInput(m::HostCatalogueSettingsQuery{advice_->proposal.target.generation,
                                                               false, confirmation.timestamp}));
        if (std::holds_alternative<DialogueFault>(operation))
            return std::get<DialogueFault>(transfer::move(operation));
        auto permit = std::exchange(advice_, {}).value();

        handoff_.emplace(HandoffCurrent{
            std::exchange(permit.proposal, {}), std::exchange(permit.handoff, {}).value(),
            permit.history_budget, std::exchange(confirmation.timestamp, {}),
            std::exchange(confirmation.handoff, {}).value(), permit.strategy});
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep handoff_checked(m::HostCatalogueSettingsReceipt value) {
        auto* handoff = &*handoff_;
        if (value.code != m::HostCatalogCode::ok || !value.setting.storage || !value.setting.view ||
            value.setting.rejected_declaration ||
            value.setting.view->active != handoff->proposal.expected_active ||
            value.setting.view->observed != handoff->proposal.expected_active) {
            settings_observed_ = false;
            observed_active_.reset();
            return finish_handoff(true, fault(DialogueCode::stale));
        }

        auto captured = memory_->read()->handoff_source(handoff);
        if (std::holds_alternative<DialogueFault>(captured))
            return finish_handoff(true, std::get<DialogueFault>(transfer::move(captured)));
        auto source =
            std::get<std::pair<pr::CompactProjection, ir::MessageBatch>>(transfer::move(captured));
        lease::access::make_rw(handoff->fixed).assign(std::exchange(source.second, {}));
        auto step = start_compact({handoff->options.run,
                                   handoff->timestamp,
                                   handoff->options.timezone,
                                   handoff->proposal.target.generation,
                                   handoff->request.policy,
                                   handoff->request.limits,
                                   handoff->options.timeout_ms,
                                   std::exchange(handoff->options.next_authors, {}),
                                   handoff->options.memory_proposals,
                                   {},
                                   handoff->options.frozen_tools,
                                   handoff->options.tool_choice},
                                  transfer::move(source).first);
        if (std::holds_alternative<DialogueFault>(step))
            return finish_handoff(true, std::get<DialogueFault>(transfer::move(step)));
        return step;
    }
    DialogueStep reassess_handoff() {
        auto* handoff = &*handoff_;
        auto const* request = &handoff->request;
        m::HostGenerationPolicyQuery query{request->endpoint,
                                           request->digest,
                                           request->generation,
                                           request->policy,
                                           {},
                                           false,
                                           ""};
        auto captured = memory_->write->reassess(handoff, transfer::move(query));
        if (std::holds_alternative<h::TableOutcome>(captured))
            return finish_handoff(
                true, history_fault(std::get<h::TableOutcome>(transfer::move(captured))));
        if (std::holds_alternative<pr::EpochFailure>(captured))
            return finish_handoff(true, fault(DialogueCode::prompt, std::get<pr::EpochFailure>(
                                                                        transfer::move(captured))));
        auto operation = model_operation<E::AdviseHandoff>(
            DialogueOperation::handoff_advice,
            m::ModelControlInput(std::get<m::HostCatalogueSwitchQuery>(transfer::move(captured))));
        if (std::holds_alternative<DialogueFault>(operation))
            return finish_handoff(true, std::get<DialogueFault>(transfer::move(operation)));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep handoff_advised(m::HostCatalogueSwitchReceipt value) {
        auto* handoff = &*handoff_;
        handoff->report.reassessment.emplace(transfer::move(value));
        auto const* receipt = &*handoff->report.reassessment;
        auto level = m::policy::level_index(handoff->proposal.level);
        if (receipt->admission.code != m::HostCatalogCode::ok || !receipt->admission.storage ||
            receipt->admission.result.decision.code != m::policy::Code::ok ||
            !receipt->admission.replay_pin || !receipt->assessment ||
            receipt->assessment->code != m::budget::Code::ok ||
            !receipt->assessment->advice.fixed_fits ||
            receipt->assessment->advice.compact_required || !level ||
            receipt->admission.result.decision.level != level)
            return finish_handoff(true, fault(DialogueCode::advice_required));
        auto const* target = &receipt->admission.replay_pin->policy()->catalog;
        auto const* wanted = &handoff->proposal.target;
        if (!*target || (*target)->owner != wanted->owner ||
            (*target)->generation != wanted->generation ||
            (*target)->endpoint != wanted->endpoint || (*target)->digest != wanted->digest)
            return finish_handoff(true, fault(DialogueCode::stale));
        auto operation = model_operation<E::SelectHandoff>(
            DialogueOperation::handoff_select, m::ModelControlInput(m::HostBoundSelectionCommit{
                                                   handoff->proposal, handoff->timestamp}));
        if (std::holds_alternative<DialogueFault>(operation))
            return finish_handoff(true, std::get<DialogueFault>(transfer::move(operation)));
        return std::get<DialogueWait>(transfer::move(operation));
    }
    DialogueStep handoff_selected(m::HostSelectionReceipt value) {
        observe_selection(&value);
        handoff_->report.selection.emplace(transfer::move(value));
        return finish_handoff(true, settings_observed_
                                        ? std::nullopt
                                        : std::optional<DialogueFault>{fault(DialogueCode::model)});
    }
    void observe_settings(m::settings::SelectionView const* view, bool selected) {
        if (view && view->observed)
            observed_active_.emplace(*view->observed);
        else
            observed_active_.reset();
        if (view && (selected || view->active))
            observed_effort_.emplace(view->effort);
        else
            observed_effort_.reset();
        if (view && view->route)
            effort_route_.emplace(*view->route);
        else
            effort_route_.reset();
    }
    void observe_selection(m::HostSelectionReceipt const* selected) {
        settings_observed_ = selected->code == m::HostSelectionCode::ok && !selected->ticket &&
                             selected->access_settled && selected->keepalive_cleared &&
                             selected->transport_retired && selected->settings_committed &&
                             selected->published && selected->setting.storage &&
                             selected->setting.storage.extent == m::settings::Extent::committed &&
                             selected->setting.view;
        observe_settings(settings_observed_ ? &*selected->setting.view : nullptr, true);
    }
    DialogueStep controlled(DialogueTicket ticket, m::ModelControlResult result) {
        bool confirmable = false, compact_confirmable = false;
        std::optional<DialogueFault> refusal;
        std::optional<DialogueAdviceTarget> advice_target;
        if (auto* bound = std::get_if<m::settings::Reply>(&result)) {
            settings_bound_ = bool(*bound);
            settings_observed_ = false;
            observed_active_.reset();
        } else if (auto* captured = std::get_if<m::HostCatalogueSettingsReceipt>(&result)) {
            settings_observed_ = captured->code == m::HostCatalogCode::ok &&
                                 captured->setting.storage && captured->setting.view &&
                                 !captured->setting.rejected_declaration;
            observe_settings(settings_observed_ ? &*captured->setting.view : nullptr, false);

        } else if (auto* effort = std::get_if<m::HostCatalogueEffortReceipt>(&result)) {
            if ((effort->code == m::HostCatalogCode::ok &&
                 (!effort->setting.storage ||
                  effort->setting.storage.extent != m::settings::Extent::committed)) ||
                effort->setting.storage.extent == m::settings::Extent::unknown)
                settings_observed_ = false;
            if (settings_observed_ && effort->code == m::HostCatalogCode::ok) {
                if (effort->setting.view && effort->setting.view->active == observed_active_ &&
                    effort->setting.view->observed == observed_active_)
                    observed_effort_.emplace(effort->setting.view->effort);
                else
                    observed_effort_.reset();
            }
        } else if (auto* effort = std::get_if<m::HostCatalogueEffortReadReceipt>(&result)) {
            if (!effort->storage)
                settings_observed_ = false;
            else if (settings_observed_ && effort->code == m::HostCatalogCode::ok &&
                     observed_active_) {
                for (auto entry = effort->entries.cbegin(); entry != effort->entries.cend();
                     ++entry)
                    if (entry->endpoint == *observed_active_) {
                        if (entry->effective)
                            observed_effort_.emplace(*entry->effective);
                        else
                            observed_effort_.reset();
                    }
            }
        } else if (auto* refreshed = std::get_if<m::HostCatalogueRefreshReceipt>(&result)) {
            if (refreshed->published) {
                public_summaries_.reset();
                if (refreshed->catalogue)
                    if (auto* receipt = std::get_if<m::HostCatalogReceipt>(&*refreshed->catalogue);
                        receipt && receipt->generation == refreshed->generation)
                        observe_catalogue(&*receipt);
            }
            if (!refreshed->ready || !refreshed->selection ||
                refreshed->selection->active != observed_active_ ||
                refreshed->selection->observed != observed_active_) {
                settings_observed_ = false;
                observed_active_.reset();
                if (refreshed->ready) {
                    refreshed->ready = false;
                    refreshed->code = refreshed->published
                                          ? m::HostCatalogueRefreshCode::post_commit
                                          : m::HostCatalogueRefreshCode::settings;
                }
            } else if (settings_observed_) {
                observe_settings(&*refreshed->selection, false);
            }
        } else if (auto* selected = std::get_if<m::HostSelectionReceipt>(&result)) {
            // Preserve the actual model/settings commit receipt.
            observe_selection(&*selected);
        } else if (auto* assessed = std::get_if<m::HostCatalogueSwitchReceipt>(&result)) {
            if (!pending_proposal_) {
                settings_observed_ = false;
                advice_.reset();
                if (!phase_.dispatch<E::Fault>())
                    return fault(DialogueCode::invariant);
                return fault(DialogueCode::invariant);
            }
            advice_target.emplace(DialogueAdviceTarget{pending_proposal_->request.endpoint,
                                                       pending_proposal_->request.level});
            if (assessed->admission.code == m::HostCatalogCode::ok && assessed->admission.storage &&
                assessed->admission.result.decision.code == m::policy::Code::ok &&
                assessed->admission.replay_pin && assessed->assessment &&
                assessed->assessment->code == m::budget::Code::ok) {
                auto const* proposal = &*pending_proposal_;
                auto const* policy = &*assessed->admission.replay_pin->policy();
                auto const* target = &policy->target;
                auto level = m::policy::level_index(proposal->request.level);
                if (target->endpoint != proposal->request.endpoint || !policy->catalog ||
                    policy->catalog->endpoint != proposal->request.endpoint ||
                    policy->catalog->generation != proposal->request.generation ||
                    policy->catalog->digest != proposal->request.digest || !level ||
                    assessed->admission.result.decision.level != level)
                    refusal.emplace(fault(DialogueCode::invalid));
                else if (assessed->assessment->advice.fixed_fits) {
                    auto selection = m::HostBoundSelectionPrepare{
                        *policy->catalog, proposal->expected_active, proposal->request.level};
                    if (!assessed->assessment->advice.compact_required) {
                        confirmable = true;
                        advice_.emplace(AdvicePermit{ticket, transfer::move(selection)});
                    } else if (proposal->expected_active &&
                               *proposal->expected_active != proposal->request.endpoint) {
                        compact_confirmable = true;
                        advice_.emplace(AdvicePermit{ticket, transfer::move(selection),
                                                     proposal->request,
                                                     assessed->assessment->advice.history_budget,
                                                     assessed->assessment->advice.strategy});
                    }
                }
            }
        }
        pending_proposal_.reset();
        if (!phase_.dispatch<E::Finish>())
            return fault(DialogueCode::invariant);
        return DialogueControlReceipt{ticket,
                                      transfer::move(result),
                                      confirmable,
                                      transfer::move(refusal),
                                      compact_confirmable,
                                      transfer::move(advice_target)};
    }
    bool side_waiting(DialogueTicket ticket, int fd) const noexcept {
        return on_owner() && side_.waiting(ticket, fd);
    }
    DialogueStep advance(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.owns(ticket))
            return model_ ? side_result(side_.advance(&*model_, ticket))
                          : DialogueStep(fault(DialogueCode::stale));
        if (!exact(ticket))
            return fault(DialogueCode::stale);
        if (auto* local = std::get_if<std::uint64_t>(&pending_->local)) {
            if (ticket.operation == DialogueOperation::reset_commit) {
                auto value = journal_->take_reset(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return reset_joined(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::restore) {
                auto value = journal_->take_restore(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return restored(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::restore_save) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return restored_active_saved(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::restore_reconcile) {
                auto value = journal_->take_archive_reconcile(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return restore_reconciled(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::compact_archive) {
                auto value = journal_->take_compact_archive(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return compact_archived(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::compact_save) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return compact_saved(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::compact_reconcile) {
                auto value = journal_->take_archive_reconcile(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return compact_reconciled(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::save_opening) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return opening_saved(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::save_round) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return round_saved(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::round_flush) {
                auto value = journal_->take_round_flush(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return round_flushed(transfer::move(value));
            }
            if (ticket.operation == DialogueOperation::save) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return saved(transfer::move(value));
            }
            return fault(DialogueCode::invariant);
        }
        auto value = model_->take_native_async(std::get<m::ModelAsyncTicket>(pending_->local));
        if (!value.status)
            return fault(DialogueCode::model, value.status); // exact pending credit remains
        if (!value.value)
            return pending_->wait;
        pending_.reset();
        auto result = transfer::move(value).value.value();
        switch (ticket.operation) {
        case DialogueOperation::handoff_check:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (std::holds_alternative<m::HostCatalogueSettingsReceipt>(*control))
                    return handoff_checked(std::get<m::HostCatalogueSettingsReceipt>(
                        std::get<m::ModelControlResult>(transfer::move(result))));
            break;
        case DialogueOperation::handoff_advice:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (std::holds_alternative<m::HostCatalogueSwitchReceipt>(*control))
                    return handoff_advised(std::get<m::HostCatalogueSwitchReceipt>(
                        std::get<m::ModelControlResult>(transfer::move(result))));
            break;
        case DialogueOperation::handoff_select:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (std::holds_alternative<m::HostSelectionReceipt>(*control))
                    return handoff_selected(std::get<m::HostSelectionReceipt>(
                        std::get<m::ModelControlResult>(transfer::move(result))));
            break;
        case DialogueOperation::compact_binding:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (std::holds_alternative<m::HostCatalogueBindingReceipt>(*control))
                    return compact_bound(std::get<m::HostCatalogueBindingReceipt>(
                        std::get<m::ModelControlResult>(transfer::move(result))));
            break;
        case DialogueOperation::compact_prepare:
            if (std::holds_alternative<m::HostCataloguePrepared>(result))
                return compact_prepared(std::get<m::HostCataloguePrepared>(transfer::move(result)));
            break;
        case DialogueOperation::compact_open:
            if (std::holds_alternative<m::HostGenerateResult>(result))
                return compact_opened(std::get<m::HostGenerateResult>(transfer::move(result)));
            break;
        case DialogueOperation::compact_observe:
            if (std::holds_alternative<m::Observed>(result))
                return compact_observed(std::get<m::Observed>(transfer::move(result)));
            break;
        case DialogueOperation::compact_join:
            if (std::holds_alternative<m::HumanCloseReceipt>(result))
                return compact_joined(std::get<m::HumanCloseReceipt>(transfer::move(result)));
            break;
        case DialogueOperation::opaque_drive:
            if (std::holds_alternative<m::CompactProgramResult>(result))
                return opaque_driven(std::get<m::CompactProgramResult>(transfer::move(result)));
            break;
        case DialogueOperation::opaque_observe:
            if (std::holds_alternative<m::Observed>(result))
                return opaque_observed(std::get<m::Observed>(transfer::move(result)));
            break;
        case DialogueOperation::opaque_join:
            if (std::holds_alternative<m::HumanCloseReceipt>(result))
                return opaque_accounted(std::get<m::HumanCloseReceipt>(transfer::move(result)));
            if (auto* item = std::get_if<m::CloseResult>(&result);
                item && compact_ && !compact_->opaque_carrier_submit)
                return opaque_joined(std::get<m::CloseResult>(transfer::move(result)));
            break;
        case DialogueOperation::opaque_finish:
            if (std::holds_alternative<m::compact::FailureDisposition>(result))
                return opaque_finished(
                    std::get<m::compact::FailureDisposition>(transfer::move(result)));
            break;
        case DialogueOperation::prepare:
            if (std::holds_alternative<m::HostCataloguePrepared>(result))
                return prepared(std::get<m::HostCataloguePrepared>(transfer::move(result)));
            break;
        case DialogueOperation::count_open:
            if (std::holds_alternative<m::HostBudgetOpening>(result))
                return count_opened(std::get<m::HostBudgetOpening>(transfer::move(result)));
            break;
        case DialogueOperation::count_observe:
            if (std::holds_alternative<m::Observed>(result))
                return count_observed(std::get<m::Observed>(transfer::move(result)));
            break;
        case DialogueOperation::count_join:
            if (std::holds_alternative<m::CloseResult>(result))
                return count_joined(std::get<m::CloseResult>(transfer::move(result)));
            break;
        case DialogueOperation::open:
            if (std::holds_alternative<m::HostGenerateResult>(result))
                return opened(std::get<m::HostGenerateResult>(transfer::move(result)));
            break;
        case DialogueOperation::observe:
            if (std::holds_alternative<m::Observed>(result))
                return observed(std::get<m::Observed>(transfer::move(result)));
            break;
        case DialogueOperation::join:
            if (std::holds_alternative<m::HumanCloseReceipt>(result))
                return joined(std::get<m::HumanCloseReceipt>(transfer::move(result)));
            break;
        case DialogueOperation::retire_cache:
            if (std::holds_alternative<m::CacheRetireResult>(result))
                return cache_retired(std::get<m::CacheRetireResult>(transfer::move(result)));
            break;
        case DialogueOperation::paid_heartbeat:
            paid_key_.reset();
            if (auto* item = std::get_if<m::PaidHeartbeatReceipt>(&result)) {
                if (item->accounting_observation) {
                    auto code = usage_observed_.accept(
                        std::exchange(item->accounting_observation, {}).value());

                    if (code != m::usage::Code::ok)
                        std::fputs("native paid cache usage observation unconfirmed\n", stderr);
                }
                if (!phase_.dispatch<E::Finish>())
                    return fault(DialogueCode::invariant);
                return std::get<m::PaidHeartbeatReceipt>(transfer::move(result));
            }
            break;
        case DialogueOperation::control:
            if (std::holds_alternative<m::ModelControlResult>(result))
                return controlled(ticket, std::get<m::ModelControlResult>(transfer::move(result)));
            break;
        default:
            break;
        }
        // An impossible receipt alternative is never treated as a successful
        // completion or an admission to send again.
        if (compact_) {
            compact_->report.cleanup.emplace(fault(DialogueCode::invariant));
            return finish_compact(false);
        }
        if (handoff_)
            return finish_handoff(false, fault(DialogueCode::invariant));
        if (turn_) {
            turn_->report.cleanup.emplace(fault(DialogueCode::invariant));
            return report_terminal(false);
        }
        if (phase_.state() == S::Controlling) {
            pending_proposal_.reset();
            advice_.reset();
            settings_observed_ = false;
            if (!phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
        }
        return fault(DialogueCode::invariant);
    }
    std::optional<DialogueFault> close_refusal() const {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (phase_.state() == S::Closed)
            return {};
        if (side_.busy() || pending_ || starting_ || turn_ || compact_ || handoff_ ||
            reset_candidate_ || cleanup_candidate_ || paid_key_ || paid_cancel_ || tool_capture_ ||
            (phase_.state() != S::Boot && phase_.state() != S::Ready &&
             phase_.state() != S::Faulted))
            return fault(DialogueCode::busy);
        return {};
    }
    DialogueClose close() {
        if (auto refused = close_refusal())
            return {false, *transfer::move(refused)};
        if (phase_.state() == S::Closed)
            return {true, {}};
        if (model_) {
            auto joined = model_->shutdown();
            if (!joined) {
                if (phase_.state() != S::Faulted && !phase_.dispatch<E::Fault>())
                    return {false, fault(DialogueCode::invariant)};
                return {false, fault(DialogueCode::model, joined)};
            }
            model_.reset();
        }
        if (journal_) {
            auto closed = journal_->close();
            if (!closed.ok()) {
                if (phase_.state() != S::Faulted && !phase_.dispatch<E::Fault>())
                    return {false, fault(DialogueCode::invariant)};
                return {false, fault(DialogueCode::storage, closed)};
            }
            journal_.reset();
        }
        reset_offer_.reset();
        passive_modules_.reset();
        passive_plan_.reset();
        memory_.reset();
        if (!phase_.dispatch<E::Close>())
            return {false, fault(DialogueCode::invariant)};
        return {true, {}};
    }
};
DialogueOwner::DialogueOwner(std::string root, p::Key key, ColdRestoreInput descriptors,
                             unsigned capacity)
    : impl_(std::make_unique<Impl>(transfer::move(root), transfer::move(key),
                                   transfer::move(descriptors), capacity)) {}
DialogueOwner::~DialogueOwner() = default;
std::variant<ModelObservation, DialogueFault>
DialogueOwner::inspect_model(std::uint64_t generation) const {
    return impl_->inspect_model(generation);
}
history::TableFrozenSpan DialogueOwner::diagnostic_history() const {
    return impl_->diagnostic_history();
}
std::variant<DialogueStatus, DialogueFault> DialogueOwner::status() const {
    return impl_->status();
}
DialogueStep DialogueOwner::start() {
    return impl_->start();
}
std::variant<m::HostCatalogReceipt, DialogueFault>
DialogueOwner::configure(m::HostCatalogUpdate input) {
    return impl_->configure(transfer::move(input));
}
std::variant<m::HostPersistedCatalogueReceipt, DialogueFault>
DialogueOwner::configure_persisted(m::HostPersistedCatalogueQuery input) {
    return impl_->configure_persisted(transfer::move(input));
}
std::variant<m::CloseResult, DialogueFault>
DialogueOwner::configure_secret_store(security::SecretStoreSetup input) {
    return impl_->configure_secret_store(transfer::move(input));
}
std::variant<pr::EpochObservation, DialogueFault> DialogueOwner::epoch() {
    return impl_->epoch();
}
std::variant<pr::EpochObservation, DialogueFault> DialogueOwner::side_epoch() {
    return impl_->side_epoch();
}
std::variant<pr::CompactProjection, DialogueFault> DialogueOwner::capture_compact() {
    return impl_->capture_compact({}, false);
}
DialogueStep DialogueOwner::compact(DialogueCompactInput input) {
    return impl_->compact(transfer::move(input));
}
DialogueHotCancel DialogueOwner::cancel_hot_compact(m::budget::PaidHotCompact value) {
    return impl_->cancel_hot_compact(transfer::move(value));
}
DialogueStep DialogueOwner::compact_active(DialogueTicket ticket, DialogueCompactInput input) {
    return impl_->compact_active(ticket, transfer::move(input));
}
DialogueStep DialogueOwner::refuse_active_compact(DialogueTicket ticket, DialogueFault error) {
    return impl_->refuse_active_compact(ticket, transfer::move(error));
}
DialogueStep DialogueOwner::abandon_active_compact(DialogueTicket ticket) {
    return impl_->abandon_active_compact(ticket);
}
std::variant<DialogueResetOffer, DialogueFault> DialogueOwner::offer_reset(bool clear_personal) {
    return impl_->offer_reset(clear_personal);
}
std::optional<DialogueFault> DialogueOwner::cancel_reset_offer() {
    return impl_->cancel_reset_offer();
}
DialogueStep DialogueOwner::reset(DialogueResetInput input) {
    return impl_->reset(transfer::move(input));
}
std::optional<bool> DialogueOwner::prompt_log(std::optional<bool> setting) {
    return impl_->prompt_log(setting);
}
DialogueStep DialogueOwner::capture_text_endpoint(model::HostTextEndpointQuery query) {
    return impl_->capture_text_endpoint(transfer::move(query));
}
DialogueStep DialogueOwner::isolated_text(IsolatedText input, TextOperation operation) {
    return impl_->isolated_text(transfer::move(input), operation);
}
DialogueStep DialogueOwner::resume_side(DialogueTicket ticket,
                                        std::vector<ir::AuthoredToolResult> results, bool cancel) {
    return impl_->resume_side(ticket, transfer::move(results), cancel);
}
DialogueStep DialogueOwner::begin(DialogueInput input) {
    return impl_->begin(transfer::move(input));
}
DialogueStep DialogueOwner::checkpoint_opening(DialogueTicket ticket) {
    return impl_->checkpoint_opening(ticket);
}
DialogueStep DialogueOwner::preflight(DialogueTicket ticket, bool finalization, bool manual_compact,
                                      std::uint64_t pending_input_tokens) {
    return impl_->preflight(ticket, finalization, manual_compact, pending_input_tokens);
}
DialogueStep DialogueOwner::submit(DialogueTicket ticket) {
    return impl_->submit(ticket);
}
DialogueStep DialogueOwner::accept(DialogueTicket ticket, bool finalization,
                                   std::string fallback_reply) {
    return impl_->accept(ticket, finalization, transfer::move(fallback_reply));
}
DialogueStep DialogueOwner::transform(DialogueTicket ticket, std::string call_id,
                                      ToolTransform input) {
    return impl_->transform(ticket, transfer::move(call_id), transfer::move(input));
}
DialogueStep DialogueOwner::record_tool_result(DialogueTicket ticket, std::string call_id,
                                               ir::AuthoredToolResult result, std::string timestamp,
                                               std::function<bool()> commit_delivery,
                                               std::optional<h::ToolSuccessHint> hint,
                                               std::vector<h::ToolContextBody> contexts) {
    return impl_->record_tool_result(ticket, transfer::move(call_id), transfer::move(result),
                                     transfer::move(timestamp), transfer::move(commit_delivery),
                                     transfer::move(hint), transfer::move(contexts));
}
std::optional<DialogueFault> DialogueOwner::publish_tool_result(
    DialogueTicket ticket, std::string id, ir::AuthoredToolResult result, std::string stamp,
    bool commit, std::optional<h::ToolSuccessHint> hint, std::vector<h::ToolContextBody> contexts) {
    return impl_->publish_tool_result(ticket, transfer::move(id), transfer::move(result),
                                      transfer::move(stamp), commit, transfer::move(hint),
                                      transfer::move(contexts));
}
channel::ToolEcho DialogueOwner::tool_echo(DialogueToolRecorded receipt, std::string_view call_id,
                                           std::string_view tag, std::uint64_t round,
                                           std::uint64_t activity_id,
                                           std::string_view alias) const {
    return impl_->tool_echo(receipt, call_id, tag, round, activity_id, alias);
}
DialogueStep DialogueOwner::finish_tool_result(DialogueTicket ticket, bool committed) {
    return impl_->finish_tool_result(ticket, committed);
}
DialogueStep DialogueOwner::abort_batch(DialogueTicket ticket) {
    return impl_->abort_batch(ticket);
}
DialogueStep DialogueOwner::seal_round(DialogueTicket ticket) {
    return impl_->seal_round(ticket);
}
bool DialogueOwner::observe_reply_debug(DialogueTicket ticket, m::PromptDebugCode code) noexcept {
    return impl_->observe_reply_debug(ticket, code);
}
DialogueStep DialogueOwner::close_turn(DialogueTicket ticket,
                                       std::optional<DialogueCloseIntent> intent) {
    return impl_->close_turn(ticket, intent);
}
DialogueStep DialogueOwner::control(DialogueControlInput input) {
    return impl_->control(transfer::move(input));
}
DialogueStep DialogueOwner::paid_heartbeat(m::PaidHeartbeat value) {
    return impl_->paid_heartbeat(transfer::move(value));
}
m::ModelAsyncOpened DialogueOwner::begin_tool_capture(m::HostTextEndpointQuery query) {
    return impl_->begin_tool_capture(transfer::move(query));
}
ToolCaptureTaken DialogueOwner::take_tool_capture(m::ModelAsyncTicket ticket) {
    return impl_->take_tool_capture(ticket);
}
m::ModelAsyncOpened DialogueOwner::begin_paid_cancel(m::PaidHeartbeatCancel value) {
    return impl_->begin_paid_cancel(transfer::move(value));
}
DialoguePaidCancelTaken DialogueOwner::take_paid_cancel(m::ModelAsyncTicket ticket) {
    return impl_->take_paid_cancel(ticket);
}
DialogueStep DialogueOwner::advance(DialogueTicket ticket) {
    return impl_->advance(ticket);
}
bool DialogueOwner::side_waiting(DialogueTicket ticket, int fd) const noexcept {
    return impl_->side_waiting(ticket, fd);
}
std::variant<DialogueClarified, DialogueFault>
DialogueOwner::clarify(DialogueTicket ticket, std::vector<DialogueClarification> values,
                       std::string timestamp) {
    return impl_->clarify(ticket, transfer::move(values), transfer::move(timestamp));
}
std::optional<DialogueFault> DialogueOwner::stop(DialogueTicket ticket) {
    return impl_->stop(ticket);
}
std::optional<DialogueFault> DialogueOwner::close_refusal() const {
    return impl_->close_refusal();
}
DialogueClose DialogueOwner::close() {
    return impl_->close();
}
}
