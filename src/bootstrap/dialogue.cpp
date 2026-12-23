#include "../execution/tool_activity.hpp"
#include "dialogue.hpp"
#include "passive_prompt.hpp"
#include "semantic_compact.hpp"
#include "opaque_compact.hpp"
#include "../execution/owner_cell.hpp"
#include "../prompt/model_projection.hpp"
#include "../prompt/transient_projection.hpp"
#include "../model/usage_observation.hpp"
#include "../prompt/switch_projection.hpp"
#include "pal_native/model_host_port.hpp"
#include <atomic>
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
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());
using S = Phase::State;
using E = Phase::Event;
std::uint64_t session_identity() noexcept {
    static std::atomic<std::uint64_t> next{1};
    auto value = next.load(std::memory_order_relaxed);
    while (value && value != std::numeric_limits<std::uint64_t>::max()) {
        if (next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed))
            return value;
    }
    return 0;
}
DialogueFault fault(DialogueCode code) {
    return {code, {}};
}
template <class T> DialogueFault fault(DialogueCode code, T evidence) {
    return {code, DialogueEvidence(std::move(evidence))};
}
ir::Json observation_metadata(std::optional<ir::SnapshotRef> const& ref) {
    if (!ref)
        return ir::Json::object();
    ir::Json item = {{"snapshot_id", ref->snapshot_id},
                     {"path", ref->path},
                     {"digest", ref->digest},
                     {"size_bytes", ref->size_bytes},
                     {"origin_call_id", ref->origin_call_id},
                     {"coverage", ref->coverage}};
    return {{"result_snapshots", ir::Json::array({std::move(item)})}};
}
DialogueFault history_fault(h::TableOutcome value) {
    return fault(DialogueCode::history, value);
}
DialogueFault model_fault(m::Failure value) {
    return fault(DialogueCode::model, std::move(value));
}
RecoveryEvidence recovery_evidence(ColdRestoreResult const& value) {
    return {value.code,
            value.sequence,
            value.journal_failure,
            value.manifest_failure,
            value.metadata_failure,
            value.history_failure,
            value.cut_failure,
            value.manifest};
}
bool valid_identity(std::string const& value) noexcept {
    return !value.empty() && value.find_first_not_of(" \t\r\n\v\f") != value.npos &&
           value.find('\0') == value.npos && ir::valid_utf8(value);
}
bool archive_complete(MemoryArchiveReconcileJoin const& value) noexcept {
    namespace archive = p::archive_outbox;
    return value.transport.ok() && value.checkpoint.ok() && value.archive &&
           value.archive->stage == archive::ReconcileStage::complete &&
           value.archive->receipt.code == archive::Code::ok && !value.archive->receipt.system &&
           !value.archive->receipt.cleanup;
}
bool text_only(ir::ResponseRef const& response, bool isolated = false) noexcept {
    const bool truncated = isolated && response && response->finish_reason == ir::Finish::length;
    if (!response || (!truncated && response->finish_reason != ir::Finish::stop) ||
        response->message.role != ir::Role::assistant ||
        response->message.state != ir::State::complete)
        return false;
    bool text = false;
    for (auto const& part : response->message.parts) {
        if (auto* item = std::get_if<ir::Text>(&part))
            text |= !item->text.empty();
        else if (!std::holds_alternative<ir::Reasoning>(part))
            return false;
    }
    return text || truncated;
}
std::optional<std::vector<ir::ToolCallLocator>>
extract_tool_calls(ir::ResponseRef const& response) {
    if (!response || response->message.role != ir::Role::assistant ||
        response->message.state != ir::State::complete)
        return {};
    std::vector<ir::ToolCallLocator> calls;
    std::set<std::string_view> seen;
    for (std::size_t i = 0; i < response->message.parts.size(); ++i) {
        auto const& part = response->message.parts[i];
        if (auto* call = std::get_if<ir::ToolCall>(&part)) {
            if (!valid_identity(call->call_id) || !valid_identity(call->name) ||
                !call->arguments.is_object() || !seen.insert(call->call_id).second)
                return {};
            calls.push_back({call->call_id, i});
        } else if (!std::holds_alternative<ir::Text>(part) &&
                   !std::holds_alternative<ir::Reasoning>(part))
            return {};
    }
    return calls;
}
bool valid_tool_or_text_response(ir::ResponseRef const& response) {
    if (!response || response->message.role != ir::Role::assistant ||
        response->message.state != ir::State::complete)
        return false;
    auto calls = extract_tool_calls(response);
    if (!calls)
        return false;
    if (!calls->empty())
        return response->finish_reason == ir::Finish::tool_calls ||
               response->finish_reason == ir::Finish::stop;
    return text_only(response);
}
constexpr char finalization_directive_text[] =
    "Tool execution has been terminated. Use existing observations only and produce a pure text final reply.";
constexpr char default_finalization_fallback[] =
    "I stopped the tool loop to avoid getting stuck and can only provide a text-only final reply.";
ir::ResponseRef make_fallback_answer(std::string message_id, std::string text) {
    ir::Response response{};
    response.message.role = ir::Role::assistant;
    response.message.message_id = std::move(message_id);
    response.message.state = ir::State::complete;
    response.message.semantic_kind = "assistant_reply";
    response.message.parts.emplace_back(ir::Text{std::move(text)});
    response.finish_reason = ir::Finish::stop;
    auto sealed = ir::NativeValues::seal_response(std::move(response));
    if (auto* value = std::get_if<ir::ResponseRef>(&sealed))
        return std::move(*value);
    return {};
}
bool text_contributions(std::vector<pr::EpochContribution> const& sources) noexcept {
    for (auto const& source : sources)
        if (source.context) {
            auto const& context = *source.context;
            if (!context.body.empty())
                return false;
            for (auto const& part : context.body_parts)
                if (!std::holds_alternative<ir::Text>(part))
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
TextWave reduce_text_observation(DialogueTurn& report, ir::ResponseRef& staged, m::Observed value,
                                 bool tools_enabled = false, bool isolated = false) {
    auto* observation = std::get_if<m::HostObservation>(&value);
    if (!observation) {
        report.failure = fault(DialogueCode::unsupported_response);
        return {false};
    }
    auto& semantic = observation->value;
    if (auto* result = std::get_if<m::Completed>(&semantic)) {
        report.extent = m::Extent::submitted;
        bool valid = tools_enabled ? valid_tool_or_text_response(result->response)
                                   : text_only(result->response, isolated);
        if (valid)
            staged = std::move(result->response);
        else
            report.failure = fault(DialogueCode::unsupported_response);
        return {false};
    }
    if (auto* error = std::get_if<m::Failure>(&semantic)) {
        report.extent = error->extent;
        report.failure = model_fault(std::move(*error));
        return {false};
    }
    if (std::holds_alternative<m::Cancelled>(semantic)) {
        report.cancelled = true;
        return {false};
    }
    if (auto* activity = std::get_if<m::Activity>(&semantic)) {
        if (activity->wire_send || activity->http_status || activity->first_socket_frame)
            report.extent = m::Extent::submitted;
        return {true};
    }
    if (auto* delta = std::get_if<m::TextDelta>(&semantic)) {
        report.extent = m::Extent::submitted;
        return {true, std::move(*delta)};
    }
    if (std::holds_alternative<m::ReasoningDelta>(semantic)) {
        report.extent = m::Extent::submitted;
        return {true};
    }
    if (tools_enabled && std::holds_alternative<m::ToolDelta>(semantic)) {
        report.extent = m::Extent::submitted;
        return {true};
    }
    if (auto* item = std::get_if<m::ItemCommitted>(&semantic);
        item && (item->kind == m::ItemKind::message || item->kind == m::ItemKind::reasoning ||
                 (tools_enabled && item->kind == m::ItemKind::tool_call))) {
        report.extent = m::Extent::submitted;
        return {true};
    }
    report.failure = fault(DialogueCode::unsupported_response);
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
        struct Rules {
            template <State F, Event E, State T>
            constexpr bool operator()(trans_t<F, E, T>, Machine&) const noexcept {
                return true;
            }
        };
        using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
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
        std::optional<m::HostNumber> stream;
        ir::ResponseRef staged;
        bool prompt_debug = false;
        m::HumanGenerateKind kind = m::HumanGenerateKind::side_question;
        bool measure_only = false;
        std::size_t round = 0;
        std::optional<DialogueTicket> batch{};
        std::set<std::string> seen_calls{};
    };
    std::optional<Current> current_;
    template <E Event, class Input>
    std::variant<DialogueWait, DialogueFault> arm(m::ModelHostPort& model,
                                                  DialogueOperation operation, Input input) {
        if (!session_ || next_ >= std::numeric_limits<std::uint64_t>::max())
            return fault(DialogueCode::exhausted);
        auto receipt = model.begin_native_async(m::ModelAsyncInput(std::move(input)));
        if (!receipt.status)
            return fault(DialogueCode::model, receipt.status);
        DialogueWait waiting{{session_, next_++, operation}, receipt.fd};
        pending_.emplace(Pending{waiting, receipt.ticket});
        if (!phase_.dispatch<Event>())
            return fault(DialogueCode::invariant);
        return waiting;
    }
    SideStep finish(bool healthy, std::optional<m::usage::Reply> accounting = {}) {
        if (pending_ || !current_)
            return {fault(DialogueCode::invariant)};
        auto& turn = *current_;
        if (healthy && turn.stream)
            return {fault(DialogueCode::invariant)};
        if (turn.stop)
            turn.report.cancelled = true;
        if (healthy && turn.staged && !turn.report.failure && !turn.report.cancelled &&
            turn.report.joined)
            turn.report.response = std::move(turn.staged);
        else if (healthy && !turn.report.failure && !turn.report.cancelled &&
                 !turn.report.measured_input)
            turn.report.failure = fault(DialogueCode::invariant);
        if (!(healthy ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Fault>()))
            return {fault(DialogueCode::invariant)};
        turn.report.outstanding_stream = turn.stream;
        auto report = std::move(turn.report);
        current_.reset();
        return {std::move(report), std::move(accounting)};
    }
    SideStep fail_before_stream(DialogueFault error) {
        current_->report.failure = std::move(error);
        return finish(true);
    }
    SideStep join(m::ModelHostPort& model) {
        auto& turn = *current_;
        auto result =
            arm<E::Join>(model, DialogueOperation::join,
                         m::AsyncHumanClose{*turn.stream, turn.prompt_debug,
                                            turn.prompt_debug ? turn.staged : ir::ResponseRef{},
                                            turn.report.extent,
                                            turn.prompt_debug ? turn.response : std::string{}});
        if (auto* error = std::get_if<DialogueFault>(&result)) {
            turn.report.cleanup = std::move(*error);
            return finish(false);
        }
        return {std::get<DialogueWait>(std::move(result))};
    }
    SideStep observe(m::ModelHostPort& model, std::optional<m::TextDelta> delta = {}) {
        auto& turn = *current_;
        auto result = arm<E::Observe>(model, DialogueOperation::observe,
                                      m::AsyncObserve{*turn.stream, turn.streaming});
        if (auto* error = std::get_if<DialogueFault>(&result)) {
            turn.report.failure = std::move(*error);
            return join(model);
        }
        auto wait = std::get<DialogueWait>(std::move(result));
        if (!turn.stop)
            wait.delta = std::move(delta);
        return {std::move(wait)};
    }
    SideStep prepared(m::ModelHostPort& model, m::HostCataloguePrepared value) {
        auto& turn = *current_;
        if (turn.stop)
            return finish(true);
        const auto estimate =
            value.prepared ? value.prepared->budget.count.plan.measured.estimate : 0;
        auto bound = turn.projection.bind(std::move(value), turn.timeout, turn.streaming);
        if (auto* error = std::get_if<h::TableOutcome>(&bound))
            return fail_before_stream(history_fault(*error));
        if (auto* error = std::get_if<m::Failure>(&bound))
            return fail_before_stream(model_fault(std::move(*error)));
        if (auto* refused = std::get_if<m::HostCataloguePrepared>(&bound))
            return fail_before_stream(fault(DialogueCode::model, std::move(*refused)));
        if (turn.measure_only) {
            turn.report.measured_input = estimate;
            return finish(true);
        }
        auto result =
            arm<E::Open>(model, DialogueOperation::open,
                         m::BoundHumanGenerate{{std::get<m::BoundGenerateOpening>(std::move(bound)),
                                                turn.response, turn.streaming},
                                               turn.kind,
                                               turn.prompt_debug});
        if (auto* error = std::get_if<DialogueFault>(&result))
            return fail_before_stream(std::move(*error));
        turn.report.extent = m::Extent::unknown;
        return {std::get<DialogueWait>(std::move(result))};
    }
    SideStep opened(m::ModelHostPort& model, m::HostGenerateResult value) {
        auto& turn = *current_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            turn.report.extent = error->extent;
            return fail_before_stream(model_fault(std::move(*error)));
        }
        if (auto* refused = std::get_if<m::MountReply>(&value)) {
            turn.report.extent = m::Extent::not_submitted;
            return fail_before_stream(fault(DialogueCode::model, std::move(*refused)));
        }
        auto accepted = std::get<m::HostOpened>(std::move(value));
        turn.report.debug_failure = accepted.debug_failure;
        turn.stream = accepted.id;
        bool resident = turn.kind == m::HumanGenerateKind::side_question;
        auto step = observe(model);
        if (resident)
            step.cache = m::cache_status::opened(std::move(accepted.evidence));
        return step;
    }
    SideStep observed(m::ModelHostPort& model, m::Observed value) {
        auto& turn = *current_;
        auto wave = reduce_text_observation(turn.report, turn.staged, std::move(value),
                                            turn.projection.has_tools(),
                                            turn.kind == m::HumanGenerateKind::isolated_text);
        return wave.more ? observe(model, std::move(wave.delta)) : join(model);
    }
    SideStep joined(m::HumanCloseReceipt value) {
        auto& turn = *current_;
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(turn.report.debug_failure))
            turn.report.debug_failure = value.debug_failure;
        if (auto* error = std::get_if<m::Failure>(&value.physical)) {
            turn.report.cleanup = model_fault(std::move(*error));
            return finish(false);
        }
        turn.report.joined = std::get<m::Joined>(std::move(value.physical));
        turn.stream.reset();
        if (turn.projection.has_tools() && !turn.stop && !turn.report.failure &&
            !turn.report.cancelled && turn.staged) {
            auto calls = extract_tool_calls(turn.staged);
            if (!calls)
                turn.report.failure = fault(DialogueCode::unsupported_response);
            else if (!calls->empty()) {
                if (turn.round >= 8 || calls->size() > 32 - turn.seen_calls.size() ||
                    next_ == std::numeric_limits<std::uint64_t>::max())
                    turn.report.failure = fault(DialogueCode::exhausted);
                else
                    for (auto const& call : *calls)
                        if (!turn.seen_calls.insert(call.call_id).second)
                            turn.report.failure = fault(DialogueCode::invalid);
                if (!turn.report.failure) {
                    if (!phase_.dispatch<E::ReadBatch>())
                        return {fault(DialogueCode::invariant)};
                    turn.batch = DialogueTicket{session_, next_++, DialogueOperation::record_tool};
                    auto report = std::move(turn.report);
                    turn.report = DialogueTurn{report.turn};
                    turn.report.transient = true;
                    report.response = turn.staged;
                    report.side_batch = turn.batch;
                    report.side_calls = std::move(*calls);
                    return {std::move(report), std::move(value.accounting)};
                }
            }
        }
        return finish(true, std::move(value.accounting));
    }

  public:
    SideStep resume(m::ModelHostPort& model, DialogueTicket ticket,
                    std::vector<ir::AuthoredToolResult> results, bool cancel) {
        if (!current_ || current_->batch != ticket || pending_ || phase_.state() != S::Tools)
            return {fault(DialogueCode::stale)};
        auto& turn = *current_;
        if (cancel) {
            turn.stop = true;
            return finish(true);
        }
        auto calls = extract_tool_calls(turn.staged);
        if (!calls || calls->size() != results.size())
            return fail_before_stream(fault(DialogueCode::invalid));
        for (std::size_t i = 0; i < results.size(); ++i)
            if (results[i].value.call_id != (*calls)[i].call_id ||
                results[i].value.name !=
                    std::get<ir::ToolCall>(turn.staged->message.parts[(*calls)[i].part_index]).name)
                return fail_before_stream(fault(DialogueCode::invalid));
        if (!turn.projection.append_round(turn.staged->message, std::move(results)))
            return fail_before_stream(fault(DialogueCode::prompt));
        turn.batch.reset();
        turn.staged = {};
        turn.response = turn.report.turn + "-assistant-" + std::to_string(++turn.round);
        if (!phase_.dispatch<E::Resume>())
            return {fault(DialogueCode::invariant)};
        auto result =
            arm<E::Measure>(model, DialogueOperation::prepare, turn.projection.preparation());
        if (auto* error = std::get_if<DialogueFault>(&result))
            return fail_before_stream(std::move(*error));
        return {std::get<DialogueWait>(std::move(result))};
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
    [[nodiscard]] SideStep begin(m::ModelHostPort& model, pr::TransientProjection projection,
                                 std::string turn, std::string response, std::uint32_t timeout,
                                 bool stream, bool prompt_debug,
                                 m::HumanGenerateKind kind = m::HumanGenerateKind::side_question,
                                 bool measure_only = false) {
        if (busy() || phase_.state() != S::Idle)
            return {fault(DialogueCode::busy)};
        if (!phase_.dispatch<E::Begin>())
            return {fault(DialogueCode::invariant)};
        current_.emplace(Current{
            std::move(projection), std::move(response), timeout, stream, {std::move(turn)}});
        current_->report.transient = true;
        current_->prompt_debug = prompt_debug;
        current_->kind = kind;
        current_->measure_only = measure_only;
        auto result =
            arm<E::Measure>(model, DialogueOperation::prepare, current_->projection.preparation());
        if (auto* error = std::get_if<DialogueFault>(&result))
            return fail_before_stream(std::move(*error));
        return {std::get<DialogueWait>(std::move(result))};
    }
    [[nodiscard]] std::optional<DialogueFault> stop(DialogueTicket ticket) {
        if (!pending_ || pending_->wait.ticket != ticket)
            return fault(DialogueCode::stale);
        if (!current_)
            return fault(DialogueCode::invariant);
        current_->stop = true;
        return {};
    }
    [[nodiscard]] SideStep advance(m::ModelHostPort& model, DialogueTicket ticket) {
        if (!pending_ || pending_->wait.ticket != ticket)
            return {fault(DialogueCode::stale)};
        auto value = model.take_native_async(pending_->local);
        if (!value.status)
            return {fault(DialogueCode::model, value.status)};
        if (!value.value)
            return {pending_->wait};
        pending_.reset();
        switch (ticket.operation) {
        case DialogueOperation::prepare:
            if (auto* item = std::get_if<m::HostCataloguePrepared>(&*value.value))
                return prepared(model, std::move(*item));
            break;
        case DialogueOperation::open:
            if (auto* item = std::get_if<m::HostGenerateResult>(&*value.value))
                return opened(model, std::move(*item));
            break;
        case DialogueOperation::observe:
            if (auto* item = std::get_if<m::Observed>(&*value.value))
                return observed(model, std::move(*item));
            break;
        case DialogueOperation::join:
            if (auto* item = std::get_if<m::HumanCloseReceipt>(&*value.value))
                return joined(std::move(*item));
            break;
        default:
            break;
        }
        current_->report.cleanup = fault(DialogueCode::invariant);
        return finish(false);
    }
};

}
class DialogueOwner::Impl {
    const std::thread::id owner_ = std::this_thread::get_id();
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
    std::unique_ptr<execution::OwnerCell<ColdMemory>> memory_;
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
        if (auto* failed = std::get_if<PassiveModuleFault>(&captured))
            return fault(DialogueCode::module_state, std::move(*failed));
        return std::get<PassiveContributions>(std::move(captured));
    }
    std::optional<DialogueFault> bind_turn_captures() {
        if (!turn_ || turn_->captures.empty())
            return {};
        if (!passive_plan_ || !passive_modules_ || !memory_)
            return fault(DialogueCode::invariant);
        auto key = memory_->read([&](ColdMemory const& state) {
            auto table = state.records->identity();
            auto turn = state.records->lookup(turn_->input.turn);
            return std::pair{table.outcome ? table.table : 0, turn.outcome ? turn.token.value : 0};
        });
        if (!key.first || !key.second)
            return fault(DialogueCode::reference_owner);
        if (auto failed = passive_plan_->bind_turn_captures(
                *passive_modules_, key.first, {turn_->input.turn, key.second, turn_->captures}))
            return fault(DialogueCode::module_state, std::move(*failed));
        return {};
    }
    std::variant<PassiveCheckpointCapture, DialogueFault> capture_checkpoint_modules() {
        if (!passive_modules_)
            return fault(DialogueCode::invariant);
        if (auto error = bind_turn_captures())
            return std::move(*error);
        auto captured = passive_modules_->capture_checkpoint();
        if (auto* failed = std::get_if<PassiveModuleFault>(&captured))
            return fault(DialogueCode::module_state, std::move(*failed));
        return std::get<PassiveCheckpointCapture>(std::move(captured));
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
        h::TableNumber active;
        bool record = false, stop = false, clarified = false;
        std::optional<pr::ModelProjection> projection;
        std::optional<std::string> root_effort;
        struct ReadyGeneration {
            DialogueTicket ticket;
            m::BoundGenerateOpening opening;
        };
        std::optional<ReadyGeneration> ready;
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
        std::optional<PendingCount> count;
        std::optional<m::HostNumber> stream;
        ir::ResponseRef staged, accepted;
        bool prompt_debug = false;
        std::uint64_t round = 0;
        std::string sealed_round_through;
        ir::ActiveInput side_round_prefix;
        bool batch_round = false, finalization_only = false;
        std::uint64_t batch_id = 0;
        std::vector<ir::ToolCallLocator> expected_calls;
        std::size_t recorded_calls = 0;
        std::optional<DialogueTicket> transformed{};
        // Per expected call, the context its tool declared; published together once the batch is complete.
        std::vector<std::vector<h::ToolContextBody>> tool_contexts;
        std::vector<ir::SnapshotRef> captures;
        std::string base_instructions;
        std::optional<m::RetireCacheTurn> cache_retirement;
        // The generated phase distinguishes Draft from ToolBatch and ClosingRecord.
        std::optional<DialogueTicket> completion;
        std::optional<m::HostCataloguePrepared> pending_prepared;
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
        std::variant<std::monostate, SemanticCompactProjection, OpaqueCompactProjection>
            model_projection;
        std::optional<m::HostNumber> stream;
        ir::ResponseRef response;
        std::variant<std::monostate, SemanticCompactCandidate, CompactOpaqueCandidate> candidate;
        std::optional<m::compact::AttemptId> opaque_attempt;
        bool run_open = false, opaque_submission_credit = false, opaque_carrier_submit = false;
        bool prompt_debug = false;
        std::optional<PassiveRetirementCandidate> retirement;
        std::unique_ptr<PassiveCheckpointModules> cleanup_candidate;
        std::optional<std::string> personal_epoch;
    };
    std::optional<CompactCurrent> compact_;

    bool settings_bound_ = false, settings_observed_ = false;
    std::optional<std::string> observed_active_, observed_effort_;
    std::optional<m::settings::EffortRouteRules> effort_route_;
    m::usage::Observation usage_observed_;
    std::optional<m::cache_status::Observation> last_cache_;
    std::optional<std::string> cache_endpoint_;
    void observe_cache(m::cache_status::Observation observation) {
        cache_endpoint_ = observed_active_;
        last_cache_ = std::move(observation);
    }
    std::uint64_t public_generation_{};
    std::optional<std::vector<std::string>> public_summaries_;
    void observe_catalogue(m::HostCatalogReceipt const& receipt) {
        if (receipt.code != m::HostCatalogCode::ok)
            return;
        if (public_generation_ != receipt.generation)
            last_cache_.reset();
        public_generation_ = receipt.generation;
        if (receipt.public_summaries && receipt.public_summaries->size() == receipt.count)
            public_summaries_ = receipt.public_summaries;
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
    };
    std::optional<AdvicePermit> advice_;
    struct HandoffCurrent {
        m::HostBoundSelectionPrepare proposal;
        DialogueSwitchRequest request;
        std::uint64_t history_budget;
        std::string timestamp;
        DialogueHandoffOptions options;
        ir::MessageBatch fixed;
        DialogueHandoffReport report;
    };
    std::optional<HandoffCurrent> handoff_;

    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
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
        auto receipt = model_->begin_native_async(m::ModelAsyncInput(std::move(value)));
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
            terminal_storage_fault_ = turn_->report.persistence;
        turn_->report.outstanding_stream = turn_->stream;
        auto report = std::move(turn_->report);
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
        auto retirement = std::move(*turn_->cache_retirement);
        turn_->cache_retirement.reset();
        auto operation = healthy ? model_operation<E::RetireCache>(DialogueOperation::retire_cache,
                                                                   std::move(retirement))
                                 : model_operation<E::RetireCacheOnFault>(
                                       DialogueOperation::retire_cache, std::move(retirement));
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            if (!turn_->report.cleanup)
                turn_->report.cleanup = std::move(*error);
            return finish_terminal(false);
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep cache_retired(m::CacheRetireResult result) {
        const auto state = phase_.state();
        if (state != S::RetiringCache && state != S::RetiringCacheOnFault)
            return fault(DialogueCode::invariant);
        if (auto* failure = std::get_if<m::Failure>(&result)) {
            if (!turn_->report.cleanup)
                turn_->report.cleanup = model_fault(std::move(*failure));
            return finish_terminal(false);
        }
        return finish_terminal(state == S::RetiringCache);
    }
    template <E Event = E::CloseRecord> DialogueStep request_close() {
        auto& turn = *turn_;
        if (turn.stream || pending_ || turn.completion)
            return fault(DialogueCode::invariant);
        if (turn.stop)
            turn.report.cancelled = true;
        if (turn.report.cleanup)
            return report_terminal(false);
        if (!turn.record)
            return report_terminal(true);
        turn.staged = {};
        if (!available_ticket()) {
            turn.report.cleanup = fault(DialogueCode::exhausted);
            return report_terminal(false);
        }
        if (!phase_.dispatch<Event>()) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        DialogueTicket ticket{session_, next_++, DialogueOperation::close_record};
        turn.completion = ticket;
        return DialogueCloseReady{ticket,
                                  turn.accepted,
                                  {},
                                  turn.report.failure,
                                  turn.report.cleanup,
                                  turn.report.extent,
                                  turn.report.cancelled,
                                  turn.prompt_debug};
    }
    DialogueStep accept_ready(DialogueTicket ticket, bool finalization,
                              std::string fallback_reply) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::Draft))
            return fault(DialogueCode::stale);
        auto& turn = *turn_;
        turn.completion.reset();
        if (turn.stop || turn.report.cancelled || turn.report.failure || turn.report.cleanup) {
            turn.staged = {};
            return request_close();
        }
        if (!turn.staged || !turn.projection || !turn.report.joined || turn.stream) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return request_close();
        }
        // Do not publish an answer or batch if the owner cannot issue its exact
        // subsequent completion receipt.
        if (!available_ticket() || next_ >= std::numeric_limits<std::uint64_t>::max() - 1) {
            turn.report.cleanup = fault(DialogueCode::exhausted);
            return request_close();
        }
        turn.finalization_only |= finalization;
        auto calls = turn.input.tools_enabled ? extract_tool_calls(turn.staged)
                                              : std::optional<std::vector<ir::ToolCallLocator>>(
                                                    std::vector<ir::ToolCallLocator>{});
        if (!calls) {
            turn.report.failure = fault(DialogueCode::unsupported_response);
            turn.staged = {};
            return request_close();
        }
        const bool has_calls = !calls->empty();
        if (turn.finalization_only && (has_calls || !text_only(turn.staged))) {
            // Finalization revokes tool authority without altering the prompt-cache
            // wire surface. Replace unexecuted calls or empty output with fallback text.
            auto text = fallback_reply.empty() ? std::string(default_finalization_fallback)
                                               : std::move(fallback_reply);
            turn.staged = make_fallback_answer(turn.round_response_id(), std::move(text));
            calls->clear();
        }
        auto published = memory_->write([&](ColdMemory& state) -> h::TableLookup {
            auto& table = *state.records;
            auto current = turn.projection->current(table, *state.cut);
            if (!current)
                return {current, {}};
            return table.stream_response(turn.input.turn, turn.staged, false, turn.input.timestamp);
        });
        if (!published.outcome) {
            turn.report.failure = history_fault(published.outcome);
            turn.staged = {};
            return request_close();
        }
        turn.active = published.token;
        turn.accepted = std::move(turn.staged);
        turn.report.history_accepted = true;
        if (!calls->empty()) {
            if (!phase_.dispatch<E::AcceptBatch>()) {
                turn.report.cleanup = fault(DialogueCode::invariant);
                return report_terminal(false);
            }
            turn.batch_round = true;
            turn.expected_calls = std::move(*calls);
            turn.recorded_calls = 0;
            turn.batch_id = next_++;
            DialogueTicket next_ticket{session_, next_++, DialogueOperation::record_tool};
            turn.completion = next_ticket;
            return DialogueAcceptedBatch{next_ticket, turn.batch_id, turn.accepted,
                                         turn.expected_calls, turn.prompt_debug};
        }
        turn.batch_round = false;
        return request_close<E::AcceptDraft>();
    }
    struct Publication {
        DialogueTicket ticket;
        std::string call_id;
        h::ToolRollbackPin rollback;
        std::vector<ir::SnapshotRef> captures;
        bool declared;
        std::size_t position;
    };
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
        auto& turn = *turn_;
        if (!turn.batch_round || turn.recorded_calls >= turn.expected_calls.size() ||
            turn.expected_calls[turn.recorded_calls].call_id != call_id ||
            result.value.call_id != call_id || !ir::valid_utf8(timestamp))
            return fault(DialogueCode::invalid);
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        if (turn.tool_contexts.size() != turn.expected_calls.size())
            turn.tool_contexts.resize(turn.expected_calls.size());
        turn.tool_contexts[turn.recorded_calls] = std::move(contexts);
        // The batch's last result takes the context with it: one write, the result first, then what the tools declared.
        const bool last_of_batch = turn.recorded_calls + 1 == turn.expected_calls.size();
        const bool declared =
            last_of_batch && std::any_of(turn.tool_contexts.begin(), turn.tool_contexts.end(),
                                         [](auto const& group) { return !group.empty(); });
        auto msg_id = turn.input.turn + "-tool-" + std::to_string(turn.round) + "-" +
                      std::to_string(turn.recorded_calls) + "-" + call_id;
        auto captures = result.value.snapshot_refs;
        if (!captures.empty() && !commit_delivery)
            return fault(DialogueCode::reference_owner);
        h::ToolRollbackPin proof;
        std::size_t position = 0;
        auto outcome = memory_->write([&](ColdMemory& state) -> h::TableLookup {
            auto& table = *state.records;
            auto prepared = table.prepare_typed_tool_result(
                turn.input.turn, std::move(msg_id), std::move(result), std::move(timestamp),
                bool(commit_delivery), false, std::move(hint));
            if (!prepared.outcome)
                return {prepared.outcome, {}};
            auto published = table.publish(prepared.ticket);
            if (!published) {
                auto aborted = table.abort(prepared.ticket);
                if (!aborted)
                    turn.report.cleanup = history_fault(aborted);
                return {published, {}};
            }
            position = prepared.position;
            proof = std::move(prepared.rollback);
            return {{}, prepared.token};
        });
        if (!outcome.outcome)
            return history_fault(outcome.outcome);
        turn.active = outcome.token;
        turn.completion.reset();
        publication_.emplace(Publication{ticket, std::move(call_id), std::move(proof),
                                         std::move(captures), declared, position});
        return {};
    }
    DialogueStep finish_tool_ready(DialogueTicket ticket, bool committed) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!publication_ || publication_->ticket != ticket || !turn_ ||
            phase_.state() != S::ToolBatch)
            return fault(DialogueCode::stale);
        auto publication = std::move(*publication_);
        publication_.reset();
        auto& turn = *turn_;
        turn.completion = ticket;
        if (!committed) {
            auto undone = memory_->write([&](ColdMemory& state) -> h::TableLookup {
                auto& table = *state.records;
                auto rollback = table.prepare_tool_rollback(turn.input.turn, publication.call_id,
                                                            std::move(publication.rollback), false);
                if (!rollback.outcome) {
                    turn.report.cleanup = history_fault(rollback.outcome);
                    return {rollback.outcome, {}};
                }
                auto undone = table.publish(rollback.ticket);
                if (!undone) {
                    auto aborted = table.abort(rollback.ticket);
                    if (!aborted)
                        turn.report.cleanup = history_fault(aborted);
                    return {undone, {}};
                }
                return {{}, rollback.token};
            });
            if (undone.outcome)
                turn.active = undone.token;
            else if (!turn.report.cleanup)
                turn.report.cleanup = history_fault(undone.outcome);
            return fault(DialogueCode::storage);
        }
        for (auto& ref : publication.captures)
            turn.captures.push_back(std::move(ref));
        const bool declared = publication.declared;
        if (declared) {
            // The context is a publication of its own. The table takes it once the batch's record is coherent
            // again, after the result's write: not beside a result, under a draft.
            auto context = memory_->write([&](ColdMemory& state) -> h::TableLookup {
                auto& table = *state.records;
                std::unique_ptr<p::memory_metadata::Owner> ledger;
                std::vector<std::string> ids;
                for (auto const& batch : turn.tool_contexts)
                    for (auto const& body : batch)
                        if (!body.background_id.empty())
                            ids.push_back(body.background_id);
                if (!ids.empty()) {
                    auto before = state.metadata->read();
                    if (before.code != p::memory_metadata::Code::ok)
                        return {{h::TableCode::stale, "background ledger unreadable"}, {}};
                    ids.insert(ids.end(), before.background_ids.begin(),
                               before.background_ids.end());
                    ledger = std::make_unique<p::memory_metadata::Owner>();
                    auto ready = ledger->replace(
                        {before.context_epoch, std::move(ids), std::move(before.receipts), {}});
                    if (ready.code != p::memory_metadata::Code::ok)
                        return {{h::TableCode::schema, "invalid background ledger"}, {}};
                }
                h::ToolContexts input{turn.accepted, turn.tool_contexts};
                auto prepared =
                    table.prepare_tool_contexts(turn.input.turn, std::move(input), false);
                if (!prepared.outcome)
                    return {prepared.outcome, {}};
                auto pushed = table.publish(prepared.ticket);
                if (!pushed) {
                    auto aborted = table.abort(prepared.ticket);
                    if (!aborted)
                        turn.report.cleanup = history_fault(aborted);
                    return {pushed, {}};
                }
                if (ledger)
                    state.metadata = std::move(ledger);
                return {{}, prepared.token};
            });
            if (!context.outcome)
                return history_fault(context.outcome);
            turn.active = context.token;
        }
        turn.completion.reset();
        ++turn.recorded_calls;
        if (!phase_.dispatch<E::RecordTool>()) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        DialogueTicket next_ticket{session_, next_++, DialogueOperation::record_tool};
        turn.completion = next_ticket;
        return DialogueToolRecorded{next_ticket, turn.expected_calls.size() - turn.recorded_calls,
                                    publication.position};
    }
    DialogueStep abort_batch_ready(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::ToolBatch))
            return fault(DialogueCode::stale);
        auto& turn = *turn_;
        turn.completion.reset();
        turn.batch_round = false;
        turn.stop = true;
        return request_close();
    }
    DialogueStep settle_ready(DialogueTicket ticket, std::optional<DialogueCloseIntent> intent) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::ClosingRecord) &&
            !exact_completion(ticket, S::RoundSettled) && !exact_completion(ticket, S::RoundQueued))
            return fault(DialogueCode::stale);
        auto& turn = *turn_;
        turn.completion.reset();
        if (intent == DialogueCloseIntent::interrupted)
            turn.report.cancelled = true;
        auto closure = memory_->write([&](ColdMemory& state) -> h::TableOutcome {
            auto& table = *state.records;
            auto kind = turn.report.cancelled || turn.stop ? h::CloseKind::interrupt
                        : turn.accepted && intent != DialogueCloseIntent::aborted
                            ? h::CloseKind::settle
                            : h::CloseKind::abort;
            h::CloseAction action{kind};
            if (kind != h::CloseKind::settle)
                action.reason = kind == h::CloseKind::interrupt ? "explicit turn interruption"
                                                                : "native dialogue failure";
            auto prepared = table.prepare_record_action(turn.input.turn, std::move(action), false);
            if (!prepared.outcome)
                return prepared.outcome;
            if (!prepared.changed)
                return {h::TableCode::invalid, "missing exact dialogue closure"};
            auto published = table.publish(prepared.ticket);
            if (!published) {
                auto aborted = table.abort(prepared.ticket);
                if (!aborted)
                    turn.report.cleanup = history_fault(aborted);
            }
            if (published && turn.accepted)
                turn.report.response = std::move(turn.accepted);
            return published;
        });
        if (!closure) {
            if (!turn.report.cleanup)
                turn.report.cleanup = history_fault(closure);
            if (!turn.report.failure)
                turn.report.failure = history_fault(closure);
            return report_terminal(false);
        }
        turn.report.memory_closed = true;
        auto promoted =
            memory_->write([](ColdMemory& memory) { return promote_closed_prefix(memory); });
        if (!promoted.history || promoted.cut != h::Status::ok) {
            turn.report.persistence = fault(DialogueCode::history, std::move(promoted));
            return report_terminal(false);
        }
        if (!available_ticket()) {
            turn.report.persistence = fault(DialogueCode::exhausted);
            return report_terminal(false);
        }
        auto modules = capture_checkpoint_modules();
        if (auto* failed = std::get_if<DialogueFault>(&modules)) {
            turn.report.persistence = std::move(*failed);
            return report_terminal(false);
        }
        auto captured = std::get<PassiveCheckpointCapture>(std::move(modules));
        auto receipt = memory_->write([&](ColdMemory& state) {
            return journal_->begin_save(state, "resident_checkpoint", std::move(captured.values),
                                        false, std::move(captured.snapshots));
        });
        auto operation = storage_operation<E::Save>(DialogueOperation::save, receipt);
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            turn.report.persistence = std::move(*error);
            if (pending_)
                return fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    void log_model_failure(std::string_view stage, m::Failure const& failed,
                           m::budget::CountSettlement const* fallback = nullptr) const {
        ir::Json event = {{"event", fallback ? "count_probe_failed" : "model_operation_failed"},
                          {"diagnostic_only", true},
                          {"stage", stage},
                          {"model_kind", static_cast<int>(failed.kind)},
                          {"model_extent", static_cast<int>(failed.extent)}};
        if (failed.http_status)
            event["http_status"] = *failed.http_status;
        // Only local converter refusals have a public diagnostic contract. Never
        // serialize provider detail, transport errors, request data or headers.
        if (failed.extent == m::Extent::not_submitted &&
            (failed.kind == m::FailureKind::unsupported ||
             failed.kind == m::FailureKind::invalid_request) &&
            !failed.diagnostic.empty() && failed.diagnostic.size() <= 512 &&
            ir::valid_utf8(failed.diagnostic))
            event["diagnostic"] = failed.diagnostic;
        if (turn_) {
            auto const& turn = *turn_;
            event["turn_token"] = turn.active.value;
            event["round_index"] = turn.round;
            event["catalogue_generation"] = turn.input.policy.generation;
            auto const& endpoint = turn.input.policy.endpoint;
            if (endpoint.size() <= 128 && valid_identity(endpoint))
                event["endpoint"] = endpoint;
            if (auto const& facts = turn.budget_facts) {
                using Action = m::budget::CountAction;
                event["count_action"] = facts->action == Action::required ? "required"
                                        : facts->action == Action::probe  ? "probe"
                                                                          : "local";
                event["estimate"] = facts->estimate;
                event["growth"] = facts->growth;
                event["target"] = facts->target;
                event["baseline_matched"] = facts->matched;
                event["uncertain"] = facts->uncertain;
                event["native_window"] = facts->native_window;
            }
        }
        if (stage == "count" || stage == "count_join")
            event["generation_extent"] = static_cast<int>(m::Extent::not_submitted);
        else if (stage == "generate_open")
            event["generation_extent"] = static_cast<int>(failed.extent);
        if (fallback) {
            event["conservative_estimate"] = fallback->input_tokens;
            event["target"] = fallback->target;
            event["compact_required"] = fallback->admission->compact_required;
        }
        std::fprintf(stderr, "pal-diag %s\n", event.dump().c_str());
    }
    DialogueStep fail_before_stream(DialogueFault error, std::string_view stage = "prepare") {
        if (auto* failure = std::get_if<m::Failure>(&error.evidence))
            log_model_failure(stage, *failure);
        else if (auto* receipt = std::get_if<m::HostCataloguePrepared>(&error.evidence);
                 receipt && receipt->failure)
            log_model_failure(stage, *receipt->failure);
        turn_->report.failure = std::move(error);
        return request_close();
    }
    DialogueStep schedule_measure() {
        auto& turn = *turn_;
        turn.budget_facts.reset();
        auto projection = memory_->write([&](ColdMemory& state) -> pr::ModelProjection::Result {
            if (settings_bound_ && effort_route_) {
                auto current = state.cut->read();
                if (current.status != h::Status::ok || !current.stamp)
                    return h::TableOutcome{h::TableCode::stale, "missing generation effort epoch"};
                auto const& r = *effort_route_;
                auto root =
                    state.records->generation_effort(turn.input.turn, turn.active,
                                                     {{r.model, r.shape, r.origin, r.endpoints},
                                                      current.stamp->incarnation,
                                                      current.stamp->generation,
                                                      r.levels,
                                                      r.updates});
                if (!root.outcome)
                    return root.outcome;
                turn.input.policy.request.level =
                    root.payload ? m::policy::level_index(*root.payload) : std::nullopt;
                if (root.payload && !turn.input.policy.request.level)
                    return h::TableOutcome{h::TableCode::schema,
                                           "invalid pinned generation effort"};
                turn.root_effort = std::move(root.payload);
            }
            return pr::ModelProjection::capture(*state.records, *state.cut,
                                                {{"", turn.input.turn, turn.active},
                                                 turn.input.policy,
                                                 turn.input.surface,
                                                 turn.input.limits,
                                                 turn.input.frozen_tools});
        });
        if (auto* error = std::get_if<h::TableOutcome>(&projection))
            return fail_before_stream(history_fault(*error));
        turn.projection = std::get<pr::ModelProjection>(std::move(projection));
        turn.clarified = false;
        auto preparation = turn.projection->preparation();
        preparation.require_active_route = settings_bound_;
        // Diagnostic recipes remain local-only. The common resident consumes
        // the selected model owner's actual count plan before generation.
        preparation.budget.limits.verify = turn.input.automatic_compact;
        auto operation =
            model_operation<E::Measure>(DialogueOperation::prepare, std::move(preparation));
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return fail_before_stream(std::move(*error));
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep observe(std::optional<m::TextDelta> delta = {}) {
        auto& turn = *turn_;
        auto operation = model_operation<E::Observe>(
            DialogueOperation::observe, m::AsyncObserve{*turn.stream, turn.input.stream});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            turn.report.failure = std::move(*error);
            // Opening has already produced a live stream. Join directly;
            // never invent an observation admission that did not happen.
            return join_stream();
        }
        auto wait = std::get<DialogueWait>(std::move(operation));
        if (!turn.stop)
            wait.delta = std::move(delta);
        return wait;
    }
    DialogueStep join_stream() {
        auto& turn = *turn_;
        auto operation = model_operation<E::Join>(
            DialogueOperation::join,
            m::AsyncHumanClose{*turn.stream,
                               turn.prompt_debug,
                               turn.prompt_debug ? turn.staged : ir::ResponseRef{},
                               turn.report.extent,
                               turn.prompt_debug ? turn.round_response_id() : std::string{},
                               {},
                               !turn.stop && !turn.report.failure && bool(turn.staged)});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            turn.report.cleanup = std::move(*error);
            if (pending_)
                return fault(DialogueCode::invariant);
            // Keep physical stream evidence with the host, and do not publish
            // or persist a purportedly finished turn.
            return report_terminal(false);
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep count_complete(Current::CountOutcome outcome) {
        auto& turn = *turn_;
        if (!turn.count || turn.stream) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        auto receipt = std::move(turn.count->receipt);
        turn.count.reset();
        if (!phase_.dispatch<E::CountSettled>()) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        if (turn.stop) {
            turn.report.cancelled = true;
            return request_close();
        }
        if (turn.clarified)
            return schedule_measure();
        if (auto* error = std::get_if<DialogueFault>(&outcome))
            return fail_before_stream(std::move(*error), "count");
        auto settled = std::get<m::budget::CountSettlement>(std::move(outcome));
        auto& count = receipt.prepared->budget.count;
        auto& policy = count.plan.policy;
        // Only a settled optional probe can carry a conservative admission.
        // An unmeasured required count never grants generation authority.
        if (settled.count_failure &&
            (policy.count != m::budget::CountAction::probe || !policy.terms ||
             policy.terms->required || settled.count_failure->kind == m::FailureKind::closed ||
             !settled.admission || settled.estimate_high))
            return fail_before_stream(model_fault(std::move(*settled.count_failure)), "count");
        if (!policy.terms || !settled.admission ||
            settled.admission->basis != policy.terms->admission || settled.estimate_high ||
            settled.admission->compact_required !=
                bool(settled.target && settled.input_tokens > settled.target))
            return fail_before_stream(fault(DialogueCode::invariant));
        if (auto const& failed = settled.count_failure)
            log_model_failure("count", *failed, &settled);
        policy.count = m::budget::CountAction::local;
        policy.target = settled.target;
        policy.premium = settled.premium;
        policy.admission = settled.admission;
        policy.terms.reset();
        count.seed.reset();
        count.plan.measured.estimate = settled.input_tokens;
        count.plan.measured.uncertain = false;
        return prepared(std::move(receipt));
    }
    DialogueStep count_join() {
        auto& turn = *turn_;
        auto operation = model_operation<E::JoinCount>(DialogueOperation::count_join,
                                                       m::AsyncClose{*turn.stream});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            turn.report.cleanup = std::move(*error);
            return report_terminal(false);
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep count_observe() {
        auto& turn = *turn_;
        auto operation = model_operation<E::ObserveCount>(DialogueOperation::count_observe,
                                                          m::AsyncObserve{*turn.stream});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            turn.count->outcome = std::move(*error);
            return count_join();
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep count_opened(m::HostBudgetOpening value) {
        auto& turn = *turn_;
        if (!turn.count || turn.stream) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        if (auto* opened = std::get_if<m::HostOpened>(&value)) {
            turn.stream = opened->id;
            return count_observe();
        }
        if (auto* count = std::get_if<m::budget::CountSettlement>(&value))
            return count_complete(std::move(*count));
        if (auto* failed = std::get_if<m::Failure>(&value))
            return count_complete(model_fault(std::move(*failed)));
        if (auto* mount = std::get_if<m::MountReply>(&value))
            return count_complete(fault(DialogueCode::model, std::move(*mount)));
        return count_complete(fault(DialogueCode::invariant));
    }
    DialogueStep count_observed(m::Observed value) {
        auto& turn = *turn_;
        if (!turn.count || !turn.stream) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        if (auto* count = std::get_if<m::budget::CountSettlement>(&value))
            turn.count->outcome = std::move(*count);
        else if (auto* observed = std::get_if<m::HostObservation>(&value)) {
            if (std::holds_alternative<m::Activity>(observed->value))
                return count_observe();
            if (auto* failed = std::get_if<m::Failure>(&observed->value))
                turn.count->outcome = model_fault(std::move(*failed));
            else if (std::holds_alternative<m::Cancelled>(observed->value))
                turn.count->outcome = model_fault(m::host_failure(
                    m::FailureKind::closed, m::Extent::unknown, "native budget count cancelled"));
            else
                turn.count->outcome = fault(DialogueCode::unsupported_response);
        } else
            turn.count->outcome = fault(DialogueCode::unsupported_response);
        return count_join();
    }
    DialogueStep count_joined(m::CloseResult value) {
        auto& turn = *turn_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            log_model_failure("count_join", *error);
            turn.report.cleanup = model_fault(std::move(*error));
            return report_terminal(false);
        }
        turn.stream.reset();
        if (!turn.count || !turn.count->outcome) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        return count_complete(std::move(*turn.count->outcome));
    }
    DialogueStep prepared(m::HostCataloguePrepared value) {
        auto& turn = *turn_;
        if (turn.report.cleanup)
            return report_terminal(false);
        if (turn.stop) {
            turn.report.cancelled = true;
            return request_close();
        }
        if (turn.clarified) {
            // The old read-only result was actually consumed. The new explicit
            // user input has changed R; no provider generation was submitted.
            return schedule_measure();
        }
        if (value.prepared && !turn.budget_facts) {
            auto const& plan = value.prepared->budget.count.plan;
            auto const& measured = plan.measured;
            turn.budget_facts = Current::BudgetFacts{
                plan.policy.count, measured.estimate,  measured.growth,       plan.policy.target,
                measured.matched,  measured.uncertain, measured.native_window};
        }
        if (turn.input.automatic_compact && value.admission.code == m::HostCatalogCode::ok &&
            value.admission.storage && value.admission.replay_pin &&
            value.admission.result.decision.code == m::policy::Code::ok && !value.failure &&
            value.prepared) {
            auto const& plan = value.prepared->budget.count.plan;
            if (plan.measured && plan.policy.count != m::budget::CountAction::local) {
                auto input = memory_->write([&](ColdMemory& state) {
                    return turn.projection->bind_count(*state.records, *state.cut, value,
                                                       turn.input.timeout_ms);
                });
                if (!input)
                    return fail_before_stream(fault(DialogueCode::model, std::move(value)));
                auto operation =
                    model_operation<E::OpenCount>(DialogueOperation::count_open, std::move(*input));
                if (auto* error = std::get_if<DialogueFault>(&operation))
                    return fail_before_stream(std::move(*error));
                turn.count.emplace(Current::PendingCount{std::move(value), {}});
                return std::get<DialogueWait>(std::move(operation));
            }
            // Reserve the unconsumed mailbox prefix against the settled budget.
            // This is only a fence decision. Published input gets a fresh admission.
            const bool pending_overflow =
                plan.policy.target && turn.pending_input_tokens &&
                (plan.measured.estimate >= plan.policy.target ||
                 turn.pending_input_tokens > plan.policy.target - plan.measured.estimate);
            if (plan.measured && plan.policy.count == m::budget::CountAction::local &&
                plan.policy.admission &&
                (plan.policy.admission->compact_required || pending_overflow ||
                 turn.manual_compact)) {
                if (journal_->round_queue_active()) {
                    if (!available_ticket())
                        return fail_before_stream(fault(DialogueCode::exhausted));
                    turn.pending_prepared.emplace(std::move(value));
                    auto receipt = journal_->begin_round_flush();
                    auto operation =
                        storage_operation<E::DrainRounds>(DialogueOperation::round_flush, receipt);
                    if (auto* error = std::get_if<DialogueFault>(&operation)) {
                        turn.pending_prepared.reset();
                        return fail_before_stream(std::move(*error));
                    }
                    return std::get<DialogueWait>(std::move(operation));
                }
                auto current = memory_->write([&](ColdMemory& state) {
                    return turn.projection->current(*state.records, *state.cut);
                });
                if (!current)
                    return fail_before_stream(history_fault(current));
                if (!available_ticket() || !phase_.dispatch<E::BudgetCompact>())
                    return fail_before_stream(fault(DialogueCode::exhausted));
                turn.optional_compact = turn.manual_compact &&
                                        !plan.policy.admission->compact_required &&
                                        !pending_overflow;
                DialogueTicket ticket{session_, next_++, DialogueOperation::auto_compact};
                turn.completion = ticket;
                return DialogueNeedsCompact{ticket, plan.policy.admission->basis.generation_target,
                                            plan.policy.admission->basis.reserved_output};
            }
        }
        auto bound = memory_->write([&](ColdMemory& state) {
            return turn.projection->bind_catalogue(*state.records, *state.cut, std::move(value),
                                                   turn.input.timeout_ms, turn.input.stream);
        });
        if (auto* error = std::get_if<h::TableOutcome>(&bound))
            return fail_before_stream(history_fault(*error));
        if (auto* error = std::get_if<m::Failure>(&bound))
            return fail_before_stream(model_fault(std::move(*error)));
        if (auto* refusal = std::get_if<m::HostCataloguePrepared>(&bound))
            return fail_before_stream(fault(DialogueCode::model, std::move(*refusal)));
        if (!available_ticket())
            return fail_before_stream(fault(DialogueCode::exhausted));
        if (!phase_.dispatch<E::Prepared>())
            return fail_before_stream(fault(DialogueCode::invariant));
        DialogueTicket ticket{session_, next_++, DialogueOperation::submit_generation};
        turn.ready.emplace(
            Current::ReadyGeneration{ticket, std::get<m::BoundGenerateOpening>(std::move(bound))});
        return DialoguePrepared{ticket};
    }
    DialogueStep submit_ready(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_preparation(ticket))
            return fault(DialogueCode::stale);
        auto& turn = *turn_;
        auto ready = std::move(*turn.ready);
        turn.ready.reset();
        if (turn.report.cleanup)
            return report_terminal(false);
        if (turn.stop) {
            turn.report.cancelled = true;
            return request_close();
        }
        // An explicit clarification can arrive after measurement but before
        // submission. Consume the old receipt and remeasure the new R only;
        // do not reuse its old bound opening or submit a generation.
        if (turn.clarified)
            return schedule_measure();
        if (!turn.projection)
            return fail_before_stream(fault(DialogueCode::invariant));
        auto current = memory_->write([&](ColdMemory& state) {
            return turn.projection->current(*state.records, *state.cut);
        });
        if (!current)
            return fail_before_stream(history_fault(current));
        auto operation = model_operation<E::Open>(
            DialogueOperation::open,
            m::BoundHumanGenerate{
                {std::move(ready.opening), turn.round_response_id(), turn.input.stream},
                m::HumanGenerateKind::ordinary,
                turn.prompt_debug,
                turn.input.transient ? std::string{} : turn.input.turn,
                turn.input.transient ? std::string{} : turn.sealed_round_through});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return fail_before_stream(std::move(*error));
        }
        // Submission is not inferred from an admitted FF operation.
        turn.report.extent = m::Extent::unknown;
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep opened(m::HostGenerateResult value) {
        auto& turn = *turn_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            turn.report.extent = error->extent;
            return fail_before_stream(model_fault(std::move(*error)), "generate_open");
        }
        if (auto* refusal = std::get_if<m::MountReply>(&value)) {
            turn.report.extent = m::Extent::not_submitted;
            return fail_before_stream(fault(DialogueCode::model, std::move(*refusal)));
        }
        auto accepted = std::get<m::HostOpened>(std::move(value));
        if (!m::prompt_debug_failed(turn.report.debug_failure))
            turn.report.debug_failure = accepted.debug_failure;
        turn.stream = accepted.id;
        if (accepted.cache_ownership == m::HostCacheOwnership::dialogue_turn &&
            !turn.cache_retirement)
            turn.cache_retirement.emplace(m::RetireCacheTurn{turn.input.turn});
        observe_cache(m::cache_status::opened(std::move(accepted.evidence)));
        return observe();
    }
    DialogueStep observed(m::Observed value) {
        auto& turn = *turn_;
        if (auto* observed = std::get_if<m::HostObservation>(&value))
            if (auto* failed = std::get_if<m::Failure>(&observed->value))
                log_model_failure("generate_observe", *failed);
        auto wave = reduce_text_observation(turn.report, turn.staged, std::move(value),
                                            turn.input.tools_enabled);
        return wave.more ? observe(std::move(wave.delta)) : join_stream();
    }
    template <class Report> void observe_accounting(Report& report, m::usage::Reply value) {
        auto code = usage_observed_.accept(std::move(value));
        if (code == m::usage::Code::ok)
            return;
        report.accounting_failure = code;
        if (!report.failure)
            report.failure = fault(DialogueCode::usage, code);
    }

    DialogueStep joined(m::HumanCloseReceipt value) {
        auto& turn = *turn_;
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(turn.report.debug_failure))
            turn.report.debug_failure = value.debug_failure;
        if (auto* failure = std::get_if<m::Failure>(&value.physical)) {
            log_model_failure("generate_join", *failure);
            turn.report.cleanup = model_fault(std::move(*failure));
            return report_terminal(false);
        }
        turn.report.joined = std::get<m::Joined>(std::move(value.physical));
        turn.stream.reset();
        observe_accounting(turn.report, std::move(value.accounting));
        if (turn.stop)
            turn.report.cancelled = true;
        if (turn.report.failure || turn.report.cancelled || !turn.staged)
            return request_close();
        if (!available_ticket()) {
            turn.report.cleanup = fault(DialogueCode::exhausted);
            return report_terminal(false);
        }
        if (!phase_.dispatch<E::DraftReady>()) {
            turn.report.cleanup = fault(DialogueCode::invariant);
            return report_terminal(false);
        }
        DialogueTicket ticket{session_, next_++, DialogueOperation::accept_draft};
        turn.completion = ticket;
        return DialogueDraft{ticket};
    }
    // Compact has its own explicit human admission and one live producer
    // credit. No model observation can select this entry, change route,
    // invoke a tool, or initiate another generation.
    void load_personal_if_ready() {
        if (!personal_ && personal_store_ && personal_store_->ensure_open())
            personal_ = personal_store_->read();
    }
    bool reconcile_pending_personal() {
        if (!pending_personal_ || !personal_store_)
            return true;
        if (!personal_store_->resolve(pending_personal_->epoch, pending_personal_->durable))
            return false;
        pending_personal_.reset();
        if (auto current = personal_store_->read())
            personal_ = std::move(*current);
        return true;
    }
    bool clear_personal_semantics() {
        if (!personal_store_) {
            pending_personal_.reset();
            personal_ = personal_semantics::Snapshot{};
            return true;
        }
        if (!personal_store_->clear())
            return false;
        pending_personal_.reset();
        personal_ = personal_semantics::Snapshot{};
        return true;
    }
    void restore_personal(ColdMemory const& memory) {
        if (!personal_store_ || !personal_store_->ensure_open())
            return;
        if (auto pending = personal_store_->pending()) {
            bool durable = false;
            auto observed = pr::observe_epoch(*memory.records, *memory.cut);
            if (auto* epoch = std::get_if<pr::EpochObservation>(&observed)) {
                if (!epoch->cold() && epoch->epoch == pending->epoch) {
                    auto pinned = memory.records->preamble_batch(epoch->epoch, epoch->preamble);
                    if (!pinned.outcome)
                        return; // Do not discard a pending row without an exact read.
                    durable = personal_semantics::matches(pinned.messages, pending->proposal.text);
                }
                if (!personal_store_->resolve(pending->epoch, durable)) {
                    pending_personal_ =
                        personal_semantics::PendingSettlement{pending->epoch, durable};
                    if (durable)
                        personal_ = personal_semantics::Snapshot{pending->proposal.base + 1,
                                                                 pending->proposal.text};
                    std::fputs("personal semantics pending reconciliation deferred\n", stderr);
                    return;
                }
            }
        }
        pending_personal_.reset();
        personal_ = personal_store_->read();
    }
    void stage_personal(CompactCurrent& current) {
        load_personal_if_ready();
        if (!personal_store_ || !personal_ || !current.source.next_preamble ||
            !current.input.next_authors)
            return;
        auto rebuild = [&](personal_semantics::Snapshot const& snapshot)
            -> std::optional<h::FixedPreambleCommit> {
            if (snapshot.text.empty())
                return current.source.next_preamble;
            auto authors = *current.input.next_authors;
            personal_semantics::add_author(authors, snapshot);
            auto prepared = pr::prepare_fixed_successor(current.source.stamp, std::move(authors));
            if (auto* commit = std::get_if<h::FixedPreambleCommit>(&prepared))
                return std::move(*commit);
            return {};
        };
        if (auto* semantic = std::get_if<SemanticCompactCandidate>(&current.candidate);
            semantic && semantic->personal && semantic->personal->base == personal_->revision &&
            personal_->revision < std::numeric_limits<std::int64_t>::max() &&
            reconcile_pending_personal()) {
            personal_semantics::Snapshot snapshot{personal_->revision + 1,
                                                  semantic->personal->text};
            if (auto proposed = rebuild(snapshot);
                proposed && personal_store_->stage(*semantic->personal, proposed->epoch)) {
                current.personal_epoch = proposed->epoch;
                current.source.next_preamble = std::move(*proposed);
                return;
            }
            std::fputs("personal semantics update not staged\n", stderr);
        }
        // Native/opaque Compact (or an un-staged update) only carries the existing
        // snapshot through the same canonical fixed-preamble compiler.
        if (!personal_->text.empty()) {
            if (auto carried = rebuild(*personal_))
                current.source.next_preamble = std::move(*carried);
            else
                std::fputs("personal semantics preamble unavailable\n", stderr);
        }
    }
    DialogueStep finish_compact(bool healthy, std::optional<DialogueFault> error = {}) {
        auto& current = *compact_;
        auto& report = current.report;
        if (pending_)
            return fault(DialogueCode::invariant);
        if (error)
            report.failure = std::move(error);
        if (current.stream || current.opaque_attempt)
            healthy = false;
        report.outstanding_stream = current.stream;
        report.outstanding_attempt = current.opaque_attempt;
        if (current.run_open) {
            // A partially published table must be fenced, not converted into
            // an ordinary failed run. The persisted checkpoint stays authoritative.
            if (report.install && report.install->history_published)
                healthy = false;
            else {
                auto status = memory_->write([&](ColdMemory& state) {
                    return state.cut->close_run(current.input.run, report.cancelled);
                });
                report.run_closure = status;
                if (status != h::Status::ok)
                    healthy = false;
                current.run_open = false;
            }
        }
        if (current.personal_epoch && !(report.install && report.install->history_published) &&
            !report.installed) {
            if (!personal_store_->resolve(*current.personal_epoch, false)) {
                pending_personal_ =
                    personal_semantics::PendingSettlement{*current.personal_epoch, false};
                std::fputs("personal semantics staging cleanup deferred\n", stderr);
            }
        }
        report.ready = healthy && !report.cleanup;
        // A candidate becomes a separate owner-side proposal only after
        // the exact Compact installation, checkpoint and archive receipt.
        if (report.ready && report.installed && report.checkpoint &&
            report.checkpoint->transport.ok() && report.checkpoint->reply.failure.ok() &&
            report.reconciliation && archive_complete(*report.reconciliation) && !report.failure &&
            !report.candidate_failure && !report.cancelled) {
            if (auto* text = std::get_if<SemanticCompactCandidate>(&current.candidate)) {
                report.proposal_diagnostics = text->value.proposal_diagnostics;
                if (text->value.proposal) {
                    text->value.proposal->batch = "compact_" + current.input.run;
                    report.proposal = std::move(text->value.proposal);
                }
            }
        }
        if (handoff_) {
            const bool complete = report.ready && report.installed && report.checkpoint &&
                                  report.checkpoint->transport.ok() &&
                                  report.checkpoint->reply.failure.ok() && report.reconciliation &&
                                  archive_complete(*report.reconciliation) && !report.failure &&
                                  !report.candidate_failure && !report.cancelled;
            handoff_->report.compact.emplace(std::move(report));
            compact_.reset();
            if (complete)
                return reassess_handoff();
            return finish_handoff(healthy && handoff_->report.compact->ready,
                                  fault(DialogueCode::history));
        }
        if (turn_ && current.source.active_tail) {
            const bool installed = report.ready && report.installed && report.checkpoint &&
                                   report.checkpoint->transport.ok() &&
                                   report.checkpoint->reply.failure.ok() && report.reconciliation &&
                                   archive_complete(*report.reconciliation) && !report.failure &&
                                   !report.candidate_failure;
            auto result = std::move(report);
            compact_.reset();
            auto& turn = *turn_;
            if (m::prompt_debug_failed(result.debug_failure) &&
                !m::prompt_debug_failed(turn.report.debug_failure))
                turn.report.debug_failure = result.debug_failure;
            if (installed) {
                auto next_epoch = memory_->write([](ColdMemory& state) {
                    return pr::observe_epoch(*state.records, *state.cut);
                });
                if (auto* epoch = std::get_if<pr::EpochObservation>(&next_epoch);
                    epoch && !epoch->cold() && available_ticket() &&
                    phase_.dispatch<E::ResumeActive>()) {
                    turn.input.epoch = std::move(*epoch);
                    turn.input.contributions.clear();
                    turn.input.surface.request_instructions.clear();
                    turn.projection.reset();
                    DialogueTicket ticket{session_, next_++, DialogueOperation::preflight};
                    turn.completion = ticket;
                    return DialogueActiveCompact{std::move(result), DialogueOpened{ticket}};
                }
                healthy = false;
                result.ready = false;
                result.failure = fault(DialogueCode::invariant);
            }
            if (turn.optional_compact && result.ready && !result.installed && !result.cancelled &&
                !turn.stop && !turn.report.cleanup)
                return keep_active(std::move(result));
            turn.report.failure = result.failure ? *result.failure : fault(DialogueCode::history);
            if (result.cancelled || turn.stop)
                turn.report.cancelled = true;
            auto terminal = healthy && result.ready && !result.installed
                                ? request_close<E::AbortActive>()
                                : report_terminal(false);
            if (auto* closing = std::get_if<DialogueCloseReady>(&terminal))
                return DialogueActiveCompact{std::move(result), std::move(*closing)};
            if (auto* done = std::get_if<DialogueTurn>(&terminal))
                return DialogueActiveCompact{std::move(result), std::move(*done)};
            return DialogueActiveCompact{std::move(result), fault(DialogueCode::invariant)};
        }
        if (!(report.ready ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Fault>()))
            return fault(DialogueCode::invariant);
        auto result = std::move(report);
        compact_.reset();
        return result;
    }
    DialogueStep compact_bound(m::HostCatalogueBindingReceipt selected) {
        auto& current = *compact_;
        auto& input = current.input;
        if (selected.code != m::HostCatalogCode::ok || !selected.binding)
            return finish_compact(true, fault(DialogueCode::model, std::move(selected)));
        if (input.hot_compact && current.report.cancelled)
            return finish_compact(true);
        if (current.source.active_tail &&
            (!turn_ || selected.binding->endpoint != turn_->input.policy.endpoint ||
             selected.binding->digest != turn_->input.policy.digest ||
             selected.binding->generation != turn_->input.policy.generation))
            return finish_compact(true, fault(DialogueCode::stale));
        m::HostGenerationPolicyQuery policy{selected.binding->endpoint,
                                            selected.binding->digest,
                                            input.generation,
                                            input.policy,
                                            {},
                                            false,
                                            input.timestamp};
        m::HostCataloguePreparation preparation;
        if (handoff_ &&
            selected.binding->endpoint != handoff_->proposal.expected_active.value_or(""))
            return finish_compact(true, fault(DialogueCode::stale));
        (void)reconcile_pending_personal();
        if (!input.hot_compact && !handoff_ && selected.compact_route &&
            selected.compact_route->mode == m::HostCompactMode::opaque_window) {
            auto projection = OpaqueCompactProjection::prepare(current.source, std::move(selected),
                                                               std::move(policy), input.limits,
                                                               input.run, input.frozen_tools);
            if (auto* error = std::get_if<h::TableOutcome>(&projection))
                return finish_compact(true, history_fault(*error));
            auto& owned = current.model_projection.emplace<OpaqueCompactProjection>(
                std::get<OpaqueCompactProjection>(std::move(projection)));
            preparation = owned.preparation();
        } else {
            load_personal_if_ready();
            auto projection = SemanticCompactProjection::prepare(
                current.source, std::move(selected), std::move(policy), input.limits, input.run,
                handoff_ ? std::optional<m::HostPortableHandoff>{{handoff_->proposal.target,
                                                                  handoff_->history_budget}}
                         : std::nullopt,
                current.input.memory_proposals, input.hot_compact, input.frozen_tools,
                input.tool_choice,
                current.source.next_preamble && current.input.next_authors ? personal_
                                                                           : std::nullopt);
            if (auto* error = std::get_if<h::TableOutcome>(&projection))
                return finish_compact(true, history_fault(*error));
            auto& owned = current.model_projection.emplace<SemanticCompactProjection>(
                std::get<SemanticCompactProjection>(std::move(projection)));
            preparation = owned.preparation();
        }
        auto status = memory_->write([&](ColdMemory& state) {
            return state.cut->open_run(input.run, current.source.stamp);
        });
        if (status != h::Status::ok)
            return finish_compact(
                true, fault(DialogueCode::history,
                            MemoryCheckpointAdmission{MemoryCheckpointCode::cut, {}, {}, status}));
        current.run_open = true;
        auto operation = model_operation<E::MeasureCompact>(DialogueOperation::compact_prepare,
                                                            std::move(preparation));
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return finish_compact(true, std::move(*error));
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep compact_prepared(m::HostCataloguePrepared value) {
        auto& current = *compact_;
        if (auto* opaque = std::get_if<OpaqueCompactProjection>(&current.model_projection)) {
            if (value.attempt.value)
                current.opaque_attempt = value.attempt;
            auto bound = opaque->bind(std::move(value), current.input.timeout_ms);
            if (auto* error = std::get_if<m::Failure>(&bound))
                return opaque_abort(model_fault(std::move(*error)));
            if (auto* rejected = std::get_if<m::HostCataloguePrepared>(&bound))
                return opaque_abort(fault(DialogueCode::model, std::move(*rejected)));
            auto operation = model_operation<E::DriveOpaque>(
                DialogueOperation::opaque_drive, std::get<m::BoundOpaqueAdvance>(std::move(bound)));
            if (auto* error = std::get_if<DialogueFault>(&operation))
                return opaque_abort(std::move(*error));
            return std::get<DialogueWait>(std::move(operation));
        }
        auto bound = std::get<SemanticCompactProjection>(current.model_projection)
                         .bind(std::move(value), current.input.timeout_ms);
        if (auto* error = std::get_if<m::Failure>(&bound))
            return finish_compact(true, model_fault(std::move(*error)));
        if (auto* rejected = std::get_if<m::HostCataloguePrepared>(&bound))
            return finish_compact(true, fault(DialogueCode::model, std::move(*rejected)));
        if (current.input.hot_compact && current.report.cancelled)
            return finish_compact(true);
        auto operation = model_operation<E::OpenCompact>(
            DialogueOperation::compact_open,
            m::BoundHumanGenerate{{std::get<m::BoundGenerateOpening>(std::move(bound)),
                                   current.input.run + ":response", false},
                                  m::HumanGenerateKind::semantic_compact,
                                  current.prompt_debug});
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return finish_compact(true, std::move(*error));
        current.report.extent = m::Extent::unknown;
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep compact_join_stream() {
        auto& current = *compact_;
        auto operation = model_operation<E::JoinCompact>(
            DialogueOperation::compact_join,
            m::AsyncHumanClose{
                *current.stream, current.prompt_debug,
                current.prompt_debug ? current.response : ir::ResponseRef{}, current.report.extent,
                current.prompt_debug ? current.input.run + ":response" : std::string{}});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            current.report.cleanup = std::move(*error);
            return finish_compact(false);
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep compact_observe() {
        auto& current = *compact_;
        auto operation = model_operation<E::ObserveCompact>(DialogueOperation::compact_observe,
                                                            m::AsyncObserve{*current.stream});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            current.report.failure = std::move(*error);
            return compact_join_stream();
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep compact_opened(m::HostGenerateResult value) {
        auto& current = *compact_;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            current.report.extent = error->extent;
            return finish_compact(true, model_fault(std::move(*error)));
        }
        if (auto* error = std::get_if<m::MountReply>(&value)) {
            current.report.extent = m::Extent::not_submitted;
            return finish_compact(true, fault(DialogueCode::model, std::move(*error)));
        }
        auto opened = std::get<m::HostOpened>(std::move(value));
        current.report.debug_failure = opened.debug_failure;
        current.stream = opened.id;
        if (current.input.hot_compact && current.report.cancelled) {
            // The fixed bound hot opening has no submission before its first pull.
            current.report.extent = m::Extent::not_submitted;
            return compact_join_stream();
        }
        observe_cache(m::cache_status::opened(std::move(opened.evidence)));
        return compact_observe();
    }
    DialogueStep compact_observed(m::Observed value) {
        auto& current = *compact_;
        auto* observation = std::get_if<m::HostObservation>(&value);
        if (!observation) {
            current.report.failure = fault(DialogueCode::unsupported_response);
            return compact_join_stream();
        }
        auto& semantic = observation->value;
        if (auto* result = std::get_if<m::Completed>(&semantic)) {
            current.report.extent = m::Extent::submitted;
            current.response = std::move(result->response);
            return compact_join_stream();
        }
        if (auto* failure = std::get_if<m::Failure>(&semantic)) {
            current.report.extent = failure->extent;
            current.report.failure = model_fault(std::move(*failure));
            return compact_join_stream();
        }
        if (std::holds_alternative<m::Cancelled>(semantic)) {
            current.report.cancelled = true;
            return compact_join_stream();
        }
        if (auto* activity = std::get_if<m::Activity>(&semantic)) {
            if (activity->wire_send || activity->http_status || activity->first_socket_frame)
                current.report.extent = m::Extent::submitted;
            if (current.input.hot_compact && current.report.cancelled)
                return compact_join_stream();
            return compact_observe();
        }
        current.report.failure = fault(DialogueCode::unsupported_response);
        return compact_join_stream();
    }
    DialogueStep compact_joined(m::HumanCloseReceipt value) {
        auto& current = *compact_;
        auto& report = current.report;
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(report.debug_failure))
            report.debug_failure = value.debug_failure;
        if (auto* failure = std::get_if<m::Failure>(&value.physical)) {
            report.cleanup = model_fault(std::move(*failure));
            return finish_compact(false);
        }
        report.joined = std::get<m::Joined>(std::move(value.physical));
        current.stream.reset();
        observe_accounting(report, std::move(value.accounting));
        if (current.input.hot_compact &&
            (!value.cache_retirement ||
             !std::holds_alternative<m::CacheTurnRetired>(*value.cache_retirement))) {
            report.cleanup =
                value.cache_retirement &&
                        std::holds_alternative<m::Failure>(*value.cache_retirement)
                    ? model_fault(std::move(std::get<m::Failure>(*value.cache_retirement)))
                    : fault(DialogueCode::invariant);
            return finish_compact(false);
        }
        if (report.failure || report.cancelled)
            return finish_compact(true);
        auto validated = std::get<SemanticCompactProjection>(current.model_projection)
                             .candidate(std::move(current.response));
        if (auto* error = std::get_if<m::Failure>(&validated))
            return finish_compact(true, model_fault(std::move(*error)));
        if (auto* error = std::get_if<CompactCandidateFailure>(&validated)) {
            report.candidate_failure = std::move(*error);
            return finish_compact(true);
        }
        current.candidate.emplace<SemanticCompactCandidate>(
            std::get<SemanticCompactCandidate>(std::move(validated)));
        return stage_compact_candidate();
    }
    // Model admission owns count/describe/submit/successor order. This
    // resident consumer only joins each exact physical carrier, and grants
    // a single explicit compact submission when the model program permits.
    DialogueStep opaque_abort(std::optional<DialogueFault> failure = {}) {
        auto& current = *compact_;
        if (failure)
            current.report.failure = std::move(failure);
        if (!current.opaque_attempt)
            return finish_compact(true);
        if (current.stream)
            return finish_compact(false);
        auto operation = model_operation<E::FinishOpaque>(
            DialogueOperation::opaque_finish,
            m::compact::Finish{*current.opaque_attempt,
                               current.report.extent != m::Extent::not_submitted});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            current.report.cleanup = std::move(*error);
            return finish_compact(false);
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep opaque_finished(m::compact::FailureDisposition value) {
        auto& current = *compact_;
        current.report.opaque_settlement = value;
        if (value == m::compact::FailureDisposition::invalid) {
            current.report.cleanup = fault(DialogueCode::invariant);
            return finish_compact(false);
        }
        current.opaque_attempt.reset();
        return finish_compact(true);
    }
    DialogueStep opaque_advance(bool submit) {
        auto& current = *compact_;
        if (!current.opaque_attempt || current.stream)
            return finish_compact(false, fault(DialogueCode::invariant));
        if (submit && current.opaque_submission_credit)
            return opaque_abort(fault(DialogueCode::invariant));
        auto operation = model_operation<E::DriveOpaque>(
            DialogueOperation::opaque_drive,
            m::BoundOpaqueAdvance{*current.opaque_attempt,
                                  {},
                                  submit,
                                  m::GenerationAccounting::none,
                                  submit && current.prompt_debug ? current.input.run + ":response"
                                                                 : std::string{}});
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return opaque_abort(std::move(*error));
        current.opaque_carrier_submit = submit;
        if (submit) {
            current.opaque_submission_credit = true;
            current.report.extent = m::Extent::unknown;
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep opaque_join_stream() {
        auto& current = *compact_;
        auto outcome = current.report.cancelled ? m::OpaqueDebugOutcome::cancelled
                       : current.report.failure ? m::OpaqueDebugOutcome::refused
                                                : m::OpaqueDebugOutcome::proposal;
        auto operation =
            current.opaque_carrier_submit
                ? model_operation<E::JoinOpaque>(
                      DialogueOperation::opaque_join,
                      m::AsyncHumanClose{*current.stream,
                                         current.prompt_debug,
                                         {},
                                         current.report.extent,
                                         current.prompt_debug ? current.input.run + ":response"
                                                              : std::string{},
                                         outcome})
                : model_operation<E::JoinOpaque>(DialogueOperation::opaque_join,
                                                 m::AsyncClose{*current.stream});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            current.report.cleanup = std::move(*error);
            return finish_compact(false);
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep opaque_observe() {
        auto& current = *compact_;
        auto operation = model_operation<E::ObserveOpaque>(DialogueOperation::opaque_observe,
                                                           m::AsyncObserve{*current.stream});
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            current.report.failure = std::move(*error);
            return opaque_join_stream();
        }
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep opaque_driven(m::CompactProgramResult value) {
        auto& current = *compact_;
        auto& report = current.report;
        if (auto* carrier = std::get_if<m::HostOpened>(&value)) {
            if (current.stream || !current.opaque_attempt)
                return finish_compact(false, fault(DialogueCode::invariant));
            current.stream = carrier->id;
            if (m::prompt_debug_failed(carrier->debug_failure) &&
                !m::prompt_debug_failed(report.debug_failure))
                report.debug_failure = carrier->debug_failure;
            return opaque_observe();
        }
        if (std::holds_alternative<m::CompactSubmitReady>(value))
            return opaque_advance(true);
        if (auto* result = std::get_if<m::compact::CatalogueResult>(&value)) {
            // A finalized model result has already retired its native attempt.
            current.opaque_attempt.reset();
            if (!current.opaque_submission_credit || report.extent != m::Extent::submitted ||
                !report.joined)
                return finish_compact(false, fault(DialogueCode::invariant));
            auto candidate = std::get<OpaqueCompactProjection>(current.model_projection)
                                 .candidate(std::move(*result));
            if (auto* error = std::get_if<m::Failure>(&candidate))
                return finish_compact(true, model_fault(std::move(*error)));
            if (auto* error = std::get_if<CompactCandidateFailure>(&candidate)) {
                report.candidate_failure = std::move(*error);
                return finish_compact(true);
            }
            current.candidate.emplace<CompactOpaqueCandidate>(
                std::get<CompactOpaqueCandidate>(std::move(candidate)));
            return stage_compact_candidate();
        }
        if (auto* failure = std::get_if<m::Failure>(&value)) {
            log_model_failure(current.opaque_carrier_submit ? "compact_submit" : "compact_prepare",
                              *failure);
            if (current.opaque_carrier_submit && report.extent != m::Extent::submitted)
                report.extent = failure->extent;
            return opaque_abort(model_fault(std::move(*failure)));
        }
        if (auto* failure = std::get_if<m::MountReply>(&value)) {
            if (current.opaque_carrier_submit)
                report.extent = m::Extent::not_submitted;
            return opaque_abort(fault(DialogueCode::model, std::move(*failure)));
        }
        if (auto* refusal = std::get_if<m::compact::Step>(&value))
            report.opaque_refusal = *refusal;
        else if (auto* budget = std::get_if<m::budget::Reply>(&value))
            report.opaque_budget = *budget;
        else if (!std::holds_alternative<m::CompactNeedPending>(value))
            return opaque_abort(fault(DialogueCode::invariant));
        return opaque_abort(fault(DialogueCode::model));
    }
    DialogueStep opaque_observed(m::Observed value) {
        auto& current = *compact_;
        auto& report = current.report;
        if (auto* count = std::get_if<m::compact::CountReceipt>(&value)) {
            if (current.opaque_carrier_submit)
                report.failure = fault(DialogueCode::invariant);
            else if (count->step.action == m::compact::Action::refused) {
                report.opaque_refusal = count->step;
                report.failure = fault(DialogueCode::model);
            }
            return opaque_join_stream();
        }
        if (auto* proposal = std::get_if<m::OwnedCompactProposal>(&value)) {
            if (!current.opaque_carrier_submit || !proposal->output.value ||
                !proposal->marker.value)
                report.failure = fault(DialogueCode::invariant);
            else
                report.extent = m::Extent::submitted;
            return opaque_join_stream();
        }
        auto* observed = std::get_if<m::HostObservation>(&value);
        if (observed) {
            if (auto* activity = std::get_if<m::Activity>(&observed->value)) {
                if (current.opaque_carrier_submit &&
                    (activity->wire_send || activity->http_status || activity->first_socket_frame))
                    report.extent = m::Extent::submitted;
                return opaque_observe();
            }
            if (auto* error = std::get_if<m::Failure>(&observed->value)) {
                log_model_failure(
                    current.opaque_carrier_submit ? "compact_observe" : "compact_count", *error);
                if (current.opaque_carrier_submit)
                    report.extent = error->extent;
                report.failure = model_fault(std::move(*error));
                return opaque_join_stream();
            }
            if (std::holds_alternative<m::Cancelled>(observed->value)) {
                report.cancelled = true;
                return opaque_join_stream();
            }
        }
        report.failure = fault(DialogueCode::unsupported_response);
        return opaque_join_stream();
    }
    DialogueStep opaque_accounted(m::HumanCloseReceipt value) {
        if (!compact_->opaque_carrier_submit)
            return finish_compact(false, fault(DialogueCode::invariant));
        if (m::prompt_debug_failed(value.debug_failure) &&
            !m::prompt_debug_failed(compact_->report.debug_failure))
            compact_->report.debug_failure = value.debug_failure;
        if (std::holds_alternative<m::Joined>(value.physical))
            observe_accounting(compact_->report, std::move(value.accounting));
        return opaque_joined(std::move(value.physical));
    }
    DialogueStep opaque_joined(m::CloseResult value) {
        auto& current = *compact_;
        auto& report = current.report;
        if (auto* error = std::get_if<m::Failure>(&value)) {
            report.cleanup = model_fault(std::move(*error));
            return finish_compact(false);
        }
        report.joined = std::get<m::Joined>(std::move(value));
        ++report.opaque_joins;
        current.stream.reset();
        if (report.failure || report.cancelled)
            return opaque_abort();
        return opaque_advance(false);
    }
    DialogueStep stage_compact_candidate() {
        auto& current = *compact_;
        if (current.stream || current.opaque_attempt || !current.report.joined ||
            current.report.extent != m::Extent::submitted)
            return finish_compact(false, fault(DialogueCode::invariant));
        // The current epoch is the recovery proof for a durable profile update.
        // Keep it until SQLite has promoted the update, including for opaque Compact.
        if (pending_personal_ && pending_personal_->durable && !reconcile_pending_personal())
            return finish_compact(true, fault(DialogueCode::storage));
        std::string identity;
        if (auto* text = std::get_if<SemanticCompactCandidate>(&current.candidate))
            identity = text->value.identity;
        else if (auto* opaque = std::get_if<CompactOpaqueCandidate>(&current.candidate))
            identity = opaque->identity;
        else
            return finish_compact(false, fault(DialogueCode::invariant));
        auto status = memory_->write(
            [&](ColdMemory& state) { return state.cut->ready_run(current.input.run, identity); });
        if (status != h::Status::ok)
            return finish_compact(
                false, fault(DialogueCode::history,
                             MemoryCheckpointAdmission{MemoryCheckpointCode::cut, {}, {}, status}));
        if (!available_ticket())
            return finish_compact(true, fault(DialogueCode::exhausted));
        stage_personal(current);
        auto receipt = memory_->read([&](ColdMemory const& state) {
            return journal_->begin_compact_archive(
                state,
                {current.source.stamp, current.source.source_pin, current.source.active_tail},
                current.input.run, std::move(identity), current.input.timezone,
                std::move(current.source.next_preamble));
        });
        auto operation =
            storage_operation<E::ArchiveCompact>(DialogueOperation::compact_archive, receipt);
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return finish_compact(true, std::move(*error));
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep compact_archived(MemoryArchiveJoin value) {
        auto& current = *compact_;
        current.report.stage.emplace(std::move(value));
        auto& stage = *current.report.stage;
        if (!stage.transport.ok() || !stage.staged)
            return finish_compact(false, fault(DialogueCode::storage));
        if (!available_ticket())
            return finish_compact(false, fault(DialogueCode::exhausted));
        auto modules = capture_modules();
        if (auto* failed = std::get_if<DialogueFault>(&modules))
            return finish_compact(false, std::move(*failed));
        std::optional<LogicalRetirementProof> proof;
        std::optional<SnapshotCompactProof> snapshots;
        if (current.retirement) {
            if (!current.retirement->matches_source(std::get<PassiveContributions>(modules)))
                return finish_compact(
                    false, fault(DialogueCode::storage,
                                 MemoryCheckpointAdmission{MemoryCheckpointCode::reference_owner}));
            modules = std::move(current.retirement->contributions);
            proof = std::move(current.retirement->proof);
            snapshots = std::move(current.retirement->snapshots);
        }
        auto install = memory_->write([&](ColdMemory& state) -> MemoryCompactInstall {
            if (auto* text = std::get_if<SemanticCompactCandidate>(&current.candidate))
                return journal_->begin_install_compact_text(
                    state,
                    {current.source.stamp, current.source.source_pin, current.source.active_tail},
                    current.input.run, text->value.identity, std::move(text->document),
                    current.input.timestamp, std::get<PassiveContributions>(std::move(modules)),
                    std::move(proof), std::move(snapshots));
            if (auto* opaque = std::get_if<CompactOpaqueCandidate>(&current.candidate)) {
                auto identity = opaque->identity;
                return journal_->begin_install_compact_opaque(
                    state,
                    {current.source.stamp, current.source.source_pin, current.source.active_tail},
                    current.input.run, std::move(identity), std::move(*opaque),
                    current.input.timestamp, std::get<PassiveContributions>(std::move(modules)),
                    std::move(proof), std::move(snapshots));
            }
            return {{MemoryCheckpointCode::unavailable}};
        });
        auto receipt = install.admission;
        current.report.installed = install.installed;
        if (install.installed) {
            current.run_open = false;
            if (turn_ && install.active_successor.value) {
                // A cut before the first sample retains the entire active record,
                // including any snapshot carried by its opening observation.
                turn_->active = install.active_successor;
                if (current.source.source_pin.value->cut.intra)
                    turn_->captures.clear();
                turn_->sealed_round_through.clear();
                turn_->side_round_prefix = {};
            }
            if (current.retirement)
                passive_modules_ = std::move(current.retirement->modules);
        }

        current.report.install.emplace(std::move(install));
        if (!current.report.installed)
            return finish_compact(false, fault(DialogueCode::storage, receipt));
        auto operation =
            storage_operation<E::SaveCompact>(DialogueOperation::compact_save, receipt);
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return finish_compact(false, std::move(*error));
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep compact_saved(MemorySaveJoin value) {
        auto& current = *compact_;
        current.report.checkpoint.emplace(std::move(value));
        auto& checkpoint = *current.report.checkpoint;
        if (!checkpoint.transport.ok() || !checkpoint.reply.failure.ok())
            return finish_compact(false, fault(DialogueCode::storage, checkpoint.transport.ok()
                                                                          ? checkpoint.reply.failure
                                                                          : checkpoint.transport));
        if (current.personal_epoch) {
            auto* text = std::get_if<SemanticCompactCandidate>(&current.candidate);
            if (text && text->personal) {
                // The card is already pinned in the durable epoch. Advance the
                // authoritative snapshot and record any deferred SQLite promotion.
                personal_ =
                    personal_semantics::Snapshot{text->personal->base + 1, text->personal->text};
                if (personal_store_->resolve(*current.personal_epoch, true))
                    pending_personal_.reset();
                else {
                    pending_personal_ =
                        personal_semantics::PendingSettlement{*current.personal_epoch, true};
                    std::fputs("personal semantics publication deferred for reconciliation\n",
                               stderr);
                }
            }
        }
        if (!available_ticket())
            return finish_compact(false, fault(DialogueCode::exhausted));
        std::optional<p::snapshot_retirement::Plan> cleanup;
        if (passive_modules_ && passive_modules_->pending_snapshot_retirements()) {
            auto prepared = passive_plan_->prepare_snapshot_cleanup(*passive_modules_);
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return finish_compact(false, fault(DialogueCode::module_state, std::move(*failed)));
            auto result = std::get<PassiveSnapshotCleanupCandidate>(std::move(prepared));
            current.cleanup_candidate = std::move(result.modules);
            cleanup = std::move(result.plan);
        }
        auto receipt = memory_->write([&](ColdMemory& state) {
            return journal_->begin_archive_reconcile(state, std::move(cleanup));
        });
        auto operation =
            storage_operation<E::ReconcileCompact>(DialogueOperation::compact_reconcile, receipt);
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return finish_compact(false, std::move(*error));
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep compact_reconciled(MemoryArchiveReconcileJoin value) {
        auto& current = *compact_;
        current.report.reconciliation.emplace(std::move(value));
        auto& receipt = *current.report.reconciliation;
        if (!archive_complete(receipt))
            return finish_compact(false, fault(DialogueCode::storage));
        if (bool(current.cleanup_candidate) != bool(receipt.cleanup))
            return finish_compact(false, fault(DialogueCode::invariant));
        if (current.cleanup_candidate)
            passive_modules_ = std::move(current.cleanup_candidate);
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
            auto prepared = passive_plan_->prepare_snapshot_cleanup(*passive_modules_);
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return restore_fault(fault(DialogueCode::module_state, std::move(*failed)));
            auto result = std::get<PassiveSnapshotCleanupCandidate>(std::move(prepared));
            candidate = std::move(result.modules);
            cleanup = std::move(result.plan);
        }
        auto receipt = memory_->write([&](ColdMemory& state) {
            return journal_->begin_archive_reconcile(state, std::move(cleanup));
        });
        auto operation =
            storage_operation<E::ReconcileRestored>(DialogueOperation::restore_reconcile, receipt);
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return restore_fault(std::move(*error));
        cleanup_candidate_ = std::move(candidate);
        return std::get<DialogueWait>(std::move(operation));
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
        auto result = std::move(*value.recovery);
        std::unique_ptr<ColdMemory> memory;
        bool existed = result.code == ColdRestoreCode::prepared;
        if (existed)
            memory = std::move(result.memory);
        else if (result.code == ColdRestoreCode::absent) {
            auto empty = empty_memory();
            if (auto* code = std::get_if<ColdRestoreCode>(&empty)) {
                result.code = *code;
                if (!phase_.dispatch<E::Fault>())
                    return fault(DialogueCode::invariant);
                return fault(DialogueCode::recovery, recovery_evidence(result));
            }
            memory = std::get<std::unique_ptr<ColdMemory>>(std::move(empty));
        }
        if (!memory || !memory->records || !memory->cut || !memory->metadata)
            return restore_fault(fault(DialogueCode::recovery, recovery_evidence(result)));
        if (!memory->references.outcome || memory->references.legacy)
            return restore_fault(fault(DialogueCode::reference_owner));
        restore_personal(*memory);
        auto index = memory->records->index();
        if (!index.outcome)
            return restore_fault(history_fault(index.outcome));
        if (!passive_plan_)
            return restore_fault(fault(DialogueCode::invariant));
        // The detached graph does not confer permission to resume an old request.
        // Close active records as interrupted with the normal History repair rules.
        std::size_t interrupted = 0;
        for (auto const& key : index.keys) {
            auto active = memory->records->is_active(key.id);
            if (!active.outcome)
                return restore_fault(history_fault(active.outcome));
            if (!active.seen)
                continue;
            h::CloseAction action{h::CloseKind::interrupt};
            action.reason = "resident process restart";
            action.repair_root = repair_root_;
            auto prepared =
                memory->records->prepare_record_action(key.id, std::move(action), false);
            if (!prepared.outcome)
                return restore_fault(history_fault(prepared.outcome));
            if (!prepared.changed)
                return restore_fault(fault(DialogueCode::invariant));
            auto published = memory->records->publish(prepared.ticket);
            if (!published)
                return restore_fault(history_fault(published)); // detached graph is discarded
            ++interrupted;
        }
        if (interrupted) {
            auto promoted = promote_closed_prefix(*memory);
            if (!promoted.history || promoted.cut != h::Status::ok)
                return restore_fault(fault(DialogueCode::history, std::move(promoted)));
        }
        // Bind the actual surviving per-turn snapshot inventory only after the
        // interrupted-record repair has completed in the detached Memory graph.
        auto references = memory->records->initial_snapshot_references();
        if (!references.outcome)
            return restore_fault(history_fault(references.outcome));
        std::vector<SnapshotHistoryRecord> history;
        for (auto const& row : references.rows) {
            auto* pin = std::get_if<h::ToolReferencePin>(&row);
            if (!pin || !pin->value || pin->value->legacy)
                return restore_fault(fault(DialogueCode::reference_owner));
            auto turn = memory->records->lookup(pin->value->turn_id);
            if (!turn.outcome || !turn.token.value)
                return restore_fault(fault(DialogueCode::reference_owner));
            history.push_back({pin->value->turn_id, turn.token.value, pin->value->refs});
        }
        auto table = memory->records->identity();
        if (!table.outcome || !table.table)
            return restore_fault(fault(DialogueCode::reference_owner));
        auto modules =
            passive_plan_->restore(std::move(result.module_shell), existed,
                                   memory->references.references, std::move(history), table.table);
        if (auto* failed = std::get_if<PassiveModuleFault>(&modules))
            return restore_fault(fault(DialogueCode::module_state, std::move(*failed)));
        memory_ = std::make_unique<execution::OwnerCell<ColdMemory>>(std::move(*memory));
        passive_modules_ = std::get<std::unique_ptr<PassiveCheckpointModules>>(std::move(modules));
        if (interrupted) {
            if (!available_ticket())
                return restore_fault(fault(DialogueCode::exhausted));
            starting_.emplace(DialogueStarted{result.sequence, existed, {}, interrupted});
            auto operation = begin_point_save<E::RecoverActive>(DialogueOperation::restore_save,
                                                                "restart_recovery");
            if (auto* error = std::get_if<DialogueFault>(&operation))
                return restore_fault(std::move(*error));
            return std::get<DialogueWait>(std::move(operation));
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
        auto started = std::move(*starting_);
        starting_.reset();
        if (!archive_complete(value))
            return restore_fault(fault(DialogueCode::storage, std::move(value)));
        if (bool(cleanup_candidate_) != bool(value.cleanup))
            return restore_fault(fault(DialogueCode::invariant));
        if (cleanup_candidate_) {
            // Memory joined the exact committed acknowledgement sequence. The
            // detached replacement and its durable representation publish together.
            started.sequence = value.cleanup->journal.sequence;
            passive_modules_ = std::move(cleanup_candidate_);
        }
        started.reconciliation.emplace(std::move(value));
        if (!phase_.dispatch<E::Restored>())
            return fault(DialogueCode::invariant);
        return started;
    }
    template <E Event>
    std::variant<DialogueWait, DialogueFault> begin_point_save(DialogueOperation operation,
                                                               std::string stage) {
        auto modules = capture_checkpoint_modules();
        if (auto* failed = std::get_if<DialogueFault>(&modules))
            return std::move(*failed);
        auto captured = std::get<PassiveCheckpointCapture>(std::move(modules));
        auto receipt = memory_->write([&](ColdMemory& state) {
            return journal_->begin_save(state, std::move(stage), std::move(captured.values), false,
                                        std::move(captured.snapshots));
        });
        return storage_operation<Event>(operation, receipt);
    }
    MemorySaveJoin take_checkpoint(std::uint64_t ticket) {
        auto joined = journal_->take_save(ticket);
        auto& ack = joined.reply.inbox;
        if (!joined.ready || ack.ids.empty())
            return joined;
        if (!ack.status.ok()) {
            std::fprintf(stderr,
                         "Native background inbox ACK deferred (sqlite=%d system=%d cleanup=%d)\n",
                         ack.status.sqlite, ack.status.system, ack.status.cleanup);
            return joined;
        }
        auto cleared = memory_->write([ids = std::move(ack.ids)](ColdMemory& memory) mutable {
            return memory.metadata->apply({p::memory_metadata::MutationKind::subtract_background,
                                           {0, std::move(ids), {}, {}},
                                           {}});
        });
        if (cleared.code != p::memory_metadata::Code::ok)
            std::fprintf(stderr, "Native background inbox ACK retirement deferred (metadata=%d)\n",
                         static_cast<int>(cleared.code));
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
        turn_->completion = ticket;
        return DialogueOpened{ticket, std::move(point)};
    }
    DialogueStep opening_saved(MemorySaveJoin value) {
        return opening_point<E::OpeningSaveJoined>(persistence_point(std::move(value)));
    }
    void pin_round_prefix() {
        // Pin the exact projection at seal, not a later view of the active
        // record: the next interjection or tool batch belongs to R.
        auto sealed = memory_->write([&](ColdMemory& memory) -> ir::ActiveInput {
            auto projected = memory.records->project_active(turn_->input.turn, turn_->active);
            return projected.batch.outcome ? std::move(projected.active) : ir::ActiveInput{};
        });
        if (sealed && sealed->count) {
            if (turn_->batch_round) {
                std::string_view through;
                for (auto const& slice : sealed->slices()) {
                    auto messages = slice.messages();
                    if (!messages.empty())
                        through = messages[messages.size() - 1].message_id;
                }
                if (!through.empty())
                    turn_->sealed_round_through = through;
            }
            turn_->side_round_prefix = std::move(sealed);
        }
    }
    template <E Event> DialogueStep round_point(DialoguePersistencePoint point) {
        if (pending_ || !turn_ || !turn_->accepted || turn_->completion || !available_ticket() ||
            !phase_.dispatch<Event>())
            return fault(DialogueCode::invariant);
        if (!turn_->input.transient && !std::holds_alternative<DialogueFault>(point))
            pin_round_prefix();
        DialogueTicket ticket{session_, next_++, DialogueOperation::close_record};
        turn_->completion = ticket;
        return DialogueCloseReady{ticket,
                                  turn_->accepted,
                                  std::move(point),
                                  turn_->report.failure,
                                  turn_->report.cleanup,
                                  turn_->report.extent,
                                  turn_->report.cancelled,
                                  turn_->prompt_debug,
                                  turn_->batch_round};
    }
    DialogueStep round_saved(MemorySaveJoin value) {
        return round_point<E::RoundSaveJoined>(persistence_point(std::move(value)));
    }
    DialogueStep round_flushed(MemorySaveJoin value) {
        if (!turn_ || !turn_->pending_prepared)
            return fault(DialogueCode::invariant);
        auto receipt = std::move(*turn_->pending_prepared);
        turn_->pending_prepared.reset();
        if (!value.transport.ok() || !value.reply.failure.ok())
            return fail_before_stream(fault(DialogueCode::storage, value.transport.ok()
                                                                       ? value.reply.failure
                                                                       : value.transport));
        if (!phase_.dispatch<E::RoundDrained>())
            return fail_before_stream(fault(DialogueCode::invariant));
        return prepared(std::move(receipt));
    }
    DialogueStep saved(MemorySaveJoin value) {
        auto& report = turn_->report;
        if (!value.transport.ok() || !value.reply.failure.ok()) {
            report.persistence =
                fault(DialogueCode::storage,
                      value.transport.ok() ? value.reply.failure : value.transport);
            return report_terminal(false);
        }
        report.checkpoint = DialogueCheckpoint{value.reply.sequence, value.reply.changed};
        return report_terminal(true);
    }

  public:
    Impl(std::string root, p::Key key, ColdRestoreInput descriptors, unsigned capacity)
        : repair_root_(descriptors.repair_root) {
        auto bound = PassiveCheckpointPlan::bind(
            descriptors.descriptors.current,
            (std::filesystem::path(root) / "data/result-snapshots").string());
        if (auto* failed = std::get_if<PassiveModuleFault>(&bound)) {
            graph_fault_ = fault(DialogueCode::module_state, std::move(*failed));
            return;
        }
        passive_plan_ = std::get<std::unique_ptr<PassiveCheckpointPlan>>(std::move(bound));
        if (descriptors.passive_artifacts)
            personal_store_ =
                std::make_unique<personal_semantics::Store>(descriptors.passive_artifacts->path);
        journal_ = std::make_unique<MemoryCheckpoint>(std::move(root), std::move(key),
                                                      std::move(descriptors));
        model_ = std::make_unique<m::ModelHostPort>(capacity);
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
            result.root = turn_->root_effort;
            auto const& r = *effort_route_;
            auto pin = memory_->read([&](ColdMemory const& state) {
                return state.records->latest_effort_pin({r.model, r.shape, r.origin, r.endpoints});
            });
            if (!pin.outcome)
                result.pin_unavailable = true;
            else if (!pin.payload.empty()) {
                auto doc = ir::parse_json(pin.payload);
                auto* value = std::get_if<ir::Json>(&doc);
                if (!value || !value->contains("effective") || !(*value)["effective"].is_string())
                    result.pin_unavailable = true;
                else
                    result.applied = (*value)["effective"].get<std::string>();
            }
        }
        return result;
    }
    history::TableFrozenSpan diagnostic_history() const {
        if (!on_owner())
            return {{history::TableCode::wrong_owner, "foreign diagnostic owner"}};
        if (!memory_)
            return {{history::TableCode::invalid, "memory not ready"}};
        return memory_->read(
            [](ColdMemory const& state) { return state.records->diagnostic_history(); });
    }
    std::variant<DialogueStatus, DialogueFault> status() const {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        auto phase = phase_.state();
        std::string activity;
        if (side_.faulted())
            activity = "faulted";
        else if (phase == S::Ready)
            activity = side_.busy() ? "in_turn (processing a side question)" : "idle";
        else if (phase == S::Faulted)
            activity = "faulted";
        else if (phase == S::Closed)
            activity = "closed";
        else if (phase == S::Boot || phase == S::Restoring || phase == S::RestoreSaving ||
                 phase == S::RestoreReconciling)
            activity = "starting";
        else if (phase == S::Saving || phase == S::ClosingRecord || phase == S::SealingRound ||
                 phase == S::RoundSettled)
            activity = "finalizing (finishing a turn)";
        else if (turn_)
            activity = "in_turn (processing a turn)";
        else if (compact_ || handoff_ || phase == S::Resetting)
            activity = "memory_maintenance (sleeping)";
        else
            activity = "control";
        std::optional<std::size_t> count;
        if (memory_)
            count = memory_->read([](ColdMemory const& state) -> std::optional<std::size_t> {
                auto range = state.records->index_range({0, 0});
                if (!range.outcome)
                    return {};
                return range.total;
            });
        DialogueStatus result{std::move(activity),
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
        if (result.endpoint && result.endpoint == cache_endpoint_)
            result.prompt_cache_policy = last_cache_;
        if (result.endpoint && public_generation_ && public_summaries_) {
            for (auto const& summary : *public_summaries_) {
                auto doc = ir::parse_json(summary);
                auto* row = std::get_if<ir::Json>(&doc);
                if (!row || !row->is_object() || (*row)["enabled"] != true ||
                    (*row)["endpoint_id"] != *result.endpoint)
                    continue;
                if ((*row)["model_id"].is_string())
                    result.active_model = (*row)["model_id"].get<std::string>();
                if (result.prompt_cache_policy && result.prompt_cache_policy->decision.empty() &&
                    (*row)["prompt_cache_policy"].is_object()) {
                    auto policy = std::move((*row)["prompt_cache_policy"]);
                    result.prompt_cache_policy->dialect = policy.value("dialect", "unavailable");
                    result.prompt_cache_policy->decision = policy.value("decision", "");
                }
                if ((*row)["context_window"].is_string()) {
                    auto raw = (*row)["context_window"].get<std::string>();
                    std::uint64_t limit{};
                    auto end = raw.data() + raw.size();
                    auto parsed = std::from_chars(raw.data(), end, limit);
                    if (parsed.ec == std::errc{} && parsed.ptr == end && limit)
                        result.context_window = limit;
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
            return std::move(*graph_fault_);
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
            m::usage::Configure{"joined_human_model_submissions", std::move(*timestamp)});
        auto observed = configured.code == m::usage::Code::ok && configured.accepted
                            ? model_->apply_usage(m::usage::ReadSnapshot{})
                            : std::move(configured);
        auto usage = usage_observed_.accept(std::move(observed));
        if (usage != m::usage::Code::ok) {
            if (!phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return fault(DialogueCode::usage, usage);
        }
        auto receipt =
            storage_operation<E::Restore>(DialogueOperation::restore, journal_->begin_restore());
        if (auto* error = std::get_if<DialogueFault>(&receipt)) {
            if (!pending_ && !phase_.dispatch<E::Fault>())
                return fault(DialogueCode::invariant);
            return std::move(*error);
        }
        return std::get<DialogueWait>(std::move(receipt));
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
        auto receipt = model_->configure_catalog(std::move(input));
        observe_catalogue(receipt);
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
        auto receipt = model_->configure_persisted_catalogue(std::move(input));
        if (auto* published = std::get_if<m::HostCatalogReceipt>(&receipt))
            observe_catalogue(*published);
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
        return model_->configure_secrets(std::move(input));
    }
    std::variant<pr::EpochObservation, DialogueFault> epoch() {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (phase_.state() == S::Faulted && terminal_storage_fault_)
            return *terminal_storage_fault_;
        if (phase_.state() != S::Ready || pending_ || paid_cancel_)
            return fault(DialogueCode::busy);
        auto value = memory_->read([](ColdMemory const& memory) {
            return pr::observe_epoch(*memory.records, *memory.cut);
        });
        if (auto* error = std::get_if<pr::EpochFailure>(&value))
            return fault(DialogueCode::prompt, *error);
        return std::get<pr::EpochObservation>(std::move(value));
    }
    std::variant<pr::EpochObservation, DialogueFault> side_epoch() {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!side_available())
            return fault(DialogueCode::busy);
        auto value = memory_->read(
            [](ColdMemory const& state) { return pr::observe_epoch(*state.records, *state.cut); });
        if (auto* failed = std::get_if<pr::EpochFailure>(&value))
            return fault(DialogueCode::prompt, *failed);
        return std::get<pr::EpochObservation>(std::move(value));
    }
    std::variant<pr::CompactProjection, DialogueFault>
    capture_compact(std::optional<std::vector<pr::EpochContribution>> next_authors = {},
                    bool hot = false) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ || turn_ ||
            paid_cancel_)
            return fault(DialogueCode::busy);
        auto captured = memory_->read(
            [next_authors = std::move(next_authors), hot](ColdMemory const& state) mutable {
                return pr::capture_compact_projection(*state.records, *state.cut, {}, false,
                                                      std::move(next_authors), {}, hot);
            });
        if (auto* failure = std::get_if<h::TableOutcome>(&captured))
            return history_fault(*failure);
        if (auto* failure = std::get_if<pr::EpochFailure>(&captured))
            return fault(DialogueCode::prompt, *failure);
        return std::get<pr::CompactProjection>(std::move(captured));
    }
    std::variant<DialogueResetOffer, DialogueFault> offer_reset(bool clear_personal = false) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_ || turn_ || compact_ || handoff_)
            return fault(DialogueCode::busy);
        auto current = journal_->view();
        if (current.code != MemoryCheckpointCode::ok || !current.sequence)
            return fault(DialogueCode::storage);
        auto observed = epoch();
        if (auto* failed = std::get_if<DialogueFault>(&observed))
            return std::move(*failed);
        auto epoch_value = std::get<pr::EpochObservation>(std::move(observed));
        auto now = std::chrono::steady_clock::now();
        if (reset_offer_ && reset_offer_->expires > now &&
            reset_offer_->offer.sequence == *current.sequence &&
            reset_offer_->offer.clear_personal == clear_personal &&
            reset_offer_->epoch.same(epoch_value)) {
            reset_offer_->expires = now + std::chrono::seconds(60);
            return reset_offer_->offer;
        }
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        advice_.reset();
        DialogueResetOffer offer{
            {session_, next_++, DialogueOperation::reset_offer}, *current.sequence, clear_personal};
        reset_offer_.emplace(
            ResetPermit{offer, std::move(epoch_value), now + std::chrono::seconds(60)});
        return offer;
    }
    std::optional<DialogueFault> cancel_reset_offer() {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        reset_offer_.reset();
        return {};
    }
    DialogueStep reset(DialogueResetInput input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ ||
            paid_cancel_ || turn_ || compact_ || handoff_ || reset_candidate_ || cleanup_candidate_)
            return fault(DialogueCode::busy);
        if (!reset_offer_ || reset_offer_->offer.ticket != input.offer ||
            reset_offer_->offer.clear_personal != input.clear_personal)
            return fault(DialogueCode::advice_required);
        auto permit = std::move(*reset_offer_);
        reset_offer_.reset();
        if (permit.expires <= std::chrono::steady_clock::now())
            return fault(DialogueCode::stale);
        auto current = journal_->view();
        auto observed = epoch();
        auto* epoch_value = std::get_if<pr::EpochObservation>(&observed);
        if (current.code != MemoryCheckpointCode::ok || current.sequence != permit.offer.sequence ||
            !epoch_value || !permit.epoch.same(*epoch_value))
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
        auto plan = memory_->read(
            [](ColdMemory const& state) { return state.records->logical_result_cut(); });
        if (auto* failed = std::get_if<h::TableOutcome>(&plan))
            return history_fault(std::move(*failed));
        std::unique_ptr<PassiveCheckpointModules> fresh;
        PassiveContributions contributions;
        std::optional<LogicalRetirementProof> proof;
        std::optional<SnapshotResetProof> snapshot_proof;
        auto cut = std::get<h::LogicalResultCut>(std::move(plan));
        if (passive_modules_->has_snapshot_records()) {
            auto prepared =
                passive_plan_->prepare_snapshot_reset(*passive_modules_, std::move(cut));
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return fault(DialogueCode::module_state, std::move(*failed));
            auto result = std::get<PassiveSnapshotResetCandidate>(std::move(prepared));
            fresh = std::move(result.modules);
            contributions = std::move(result.contributions);
            proof = std::move(result.logical);
            snapshot_proof = std::move(result.snapshots);
        } else if (!cut.before.empty()) {
            auto prepared =
                passive_plan_->prepare_result_retirement(*passive_modules_, std::move(cut));
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return fault(DialogueCode::module_state, std::move(*failed));
            auto result = std::get<PassiveRetirementCandidate>(std::move(prepared));
            fresh = std::move(result.modules);
            contributions = std::move(result.contributions);
            proof = std::move(result.proof);
        } else {
            auto prepared = passive_plan_->restore({}, false);
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return fault(DialogueCode::module_state, std::move(*failed));
            fresh = std::get<std::unique_ptr<PassiveCheckpointModules>>(std::move(prepared));
            auto captured = fresh->capture();
            if (auto* failed = std::get_if<PassiveModuleFault>(&captured))
                return fault(DialogueCode::module_state, std::move(*failed));
            contributions = std::get<PassiveContributions>(std::move(captured));
        }
        std::unique_ptr<PassiveCheckpointModules> cleaned;
        std::optional<p::snapshot_retirement::Plan> cleanup;
        if (fresh->pending_snapshot_retirements()) {
            auto prepared = passive_plan_->prepare_snapshot_cleanup(*fresh);
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return fault(DialogueCode::module_state, std::move(*failed));
            auto result = std::get<PassiveSnapshotCleanupCandidate>(std::move(prepared));
            cleaned = std::move(result.modules);
            cleanup = std::move(result.plan);
        }
        auto offered = memory_->write([&](ColdMemory& state) {
            return journal_->begin_reset(state, std::move(input.operation),
                                         std::move(input.timezone), std::move(contributions),
                                         std::move(proof), std::move(snapshot_proof),
                                         std::move(cleanup));
        });
        auto submitted = storage_operation<E::Reset>(DialogueOperation::reset_commit, offered);
        if (auto* failed = std::get_if<DialogueFault>(&submitted))
            return std::move(*failed);
        reset_candidate_ = std::move(fresh);
        cleanup_candidate_ = std::move(cleaned);
        reset_clear_personal_ = input.clear_personal;
        return std::get<DialogueWait>(std::move(submitted));
    }
    DialogueStep reset_joined(MemoryResetJoin joined) {
        if (!reset_candidate_)
            return fault(DialogueCode::invariant);
        bool clear_personal = std::exchange(reset_clear_personal_, false);
        DialogueResetReport report;
        report.storage = std::move(joined.receipt);
        if (report.storage && report.storage->saved && report.storage->saved->failure.ok() &&
            report.storage->saved->changed)
            report.checkpoint = report.storage->saved->sequence;
        if (joined.transport.ok() && joined.replacement && report.checkpoint) {
            // Storage has positively authenticated the successor. Publish both
            // owning values in the same resident callback, with no reentry.
            memory_ =
                std::make_unique<execution::OwnerCell<ColdMemory>>(std::move(*joined.replacement));
            passive_modules_ = std::move(reset_candidate_);
            report.published = true;
            report.ready = report.storage->phase == p::ResetCommitMachine::State::Done &&
                           report.storage->reconciled &&
                           p::reset_archive_complete(*report.storage->reconciled) &&
                           joined.cleanup.ok();
            if (report.ready && bool(cleanup_candidate_) != bool(report.storage->cleanup))
                report.ready = false;
            if (report.ready && cleanup_candidate_) {
                passive_modules_ = std::move(cleanup_candidate_);
                report.checkpoint = report.storage->cleanup->journal.sequence;
            }
            report.pending_snapshot_retirements = passive_modules_->pending_snapshot_retirements();
            if (report.ready && clear_personal) {
                if (clear_personal_semantics())
                    report.personal_cleared = true;
                else {
                    report.ready = false;
                    report.failure = fault(DialogueCode::storage);
                }
            }
        }
        reset_candidate_.reset();
        cleanup_candidate_.reset();
        if (!report.ready && !report.failure) {
            auto failure = joined.transport.ok() ? joined.cleanup : joined.transport;
            report.failure =
                failure.ok() ? fault(DialogueCode::storage) : fault(DialogueCode::storage, failure);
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
        if (auto* error = std::get_if<DialogueFault>(&source))
            return std::move(*error);
        auto captured = std::get<pr::CompactProjection>(std::move(source));
        if (input.hot_compact &&
            (!captured.source_pin.value || captured.source_pin.value->turns.empty() ||
             captured.source_pin.value->turns.back().turn_id != input.hot_compact->key.turn))
            return fault(DialogueCode::stale);
        return start_compact(std::move(input), std::move(captured));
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
        turn_->completion = ticket;
        return DialogueActiveCompact{std::move(report), DialogueOpened{ticket}};
    }
    DialogueStep refuse_active_compact(DialogueTicket ticket, DialogueFault error) {
        if (!on_owner() || !exact_completion(ticket, S::NeedsCompact))
            return fault(DialogueCode::stale);
        turn_->completion.reset();
        if (turn_->optional_compact && !turn_->stop && !turn_->report.cleanup) {
            DialogueCompactReport report;
            report.ready = true;
            report.failure = std::move(error);
            return keep_active(std::move(report));
        }
        return fail_before_stream(std::move(error));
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
        auto& turn = *turn_;
        if (turn.stop)
            return abandon_active_compact(ticket);
        if (side_.busy() || side_.faulted() || input.generation != turn.input.policy.generation ||
            !input.next_authors || !valid_identity(input.run) || input.run.size() > 256 ||
            !valid_identity(input.timestamp) || !valid_identity(input.timezone) ||
            !input.timeout_ms)
            return refuse_active_compact(ticket, fault(DialogueCode::invalid));
        auto captured = memory_->write([&](ColdMemory& state) {
            return pr::capture_compact_projection(*state.records, *state.cut, {}, false,
                                                  input.next_authors,
                                                  h::TurnKey{turn.input.turn, turn.active.value});
        });
        if (auto* error = std::get_if<h::TableOutcome>(&captured))
            return refuse_active_compact(ticket, history_fault(*error));
        if (auto* error = std::get_if<pr::EpochFailure>(&captured))
            return refuse_active_compact(ticket, fault(DialogueCode::prompt, *error));
        auto step =
            start_compact(std::move(input), std::get<pr::CompactProjection>(std::move(captured)));
        if (auto* error = std::get_if<DialogueFault>(&step))
            return refuse_active_compact(ticket, std::move(*error));
        turn.completion.reset();
        return step;
    }
    DialogueStep start_compact(DialogueCompactInput input, pr::CompactProjection source) {
        if (!passive_modules_)
            return fault(DialogueCode::invariant);
        if (auto error = bind_turn_captures())
            return std::move(*error);
        // A strong ownership refusal is known locally. Do not spend a model
        // request and stage an archive which cannot legally retire its source.
        // An intra-record cut has only unsampled input on its right. All
        // logical results and snapshots of that record belong to the source.
        const auto result_cut = source.source_pin.value->turns.size();
        auto plan = memory_->read(
            [&](ColdMemory const& state) { return state.records->logical_result_cut(result_cut); });
        if (auto* failed = std::get_if<h::TableOutcome>(&plan))
            return history_fault(std::move(*failed));
        std::optional<PassiveRetirementCandidate> retirement;
        std::optional<LogicalRetirementProof> proof;
        std::optional<SnapshotCompactProof> snapshots;
        auto cut = std::get<h::LogicalResultCut>(std::move(plan));
        if (passive_modules_->has_snapshot_records()) {
            if (!passive_plan_)
                return fault(DialogueCode::invariant);
            auto facts = memory_->read(
                [&](ColdMemory const& state) { return snapshot_compact_cut(state, result_cut); });
            if (auto* failed = std::get_if<h::TableOutcome>(&facts))
                return history_fault(std::move(*failed));
            auto prepared = passive_plan_->prepare_snapshot_compact(
                *passive_modules_, std::move(cut), std::get<SnapshotCompactCut>(std::move(facts)));
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return fault(DialogueCode::module_state, std::move(*failed));
            retirement = std::get<PassiveRetirementCandidate>(std::move(prepared));
            proof = retirement->proof;
            snapshots = retirement->snapshots;
        } else if (!cut.before.empty()) {
            if (!passive_plan_ || !passive_modules_)
                return fault(DialogueCode::invariant);
            auto prepared =
                passive_plan_->prepare_result_retirement(*passive_modules_, std::move(cut));
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                return fault(DialogueCode::module_state, std::move(*failed));
            retirement = std::get<PassiveRetirementCandidate>(std::move(prepared));
            proof = retirement->proof;
        }
        auto references = memory_->read([&](ColdMemory const& state) {
            return reference_retirement_admission(state, result_cut, proof, snapshots);
        });
        if (references.code != MemoryCheckpointCode::ok)
            return fault(DialogueCode::storage, std::move(references));
        input.policy.level.reset();
        input.policy.selection = ir::ThinkingSelection::configured;
        input.policy.configured = {m::policy::Configured::unresolved, {}};
        auto operation = model_operation<E::BindCompact>(
            DialogueOperation::compact_binding,
            m::ModelControlInput(m::HostCatalogueRouteQuery{input.generation, {}, false}));
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return std::move(*error);
        advice_.reset();
        auto id = input.run;
        const bool debug = source.active_tail && turn_ ? turn_->prompt_debug : prompt_debug_;
        compact_.emplace(CompactCurrent{std::move(input), {std::move(id)}, std::move(source)});
        compact_->prompt_debug = debug;
        compact_->retirement = std::move(retirement);
        return std::get<DialogueWait>(std::move(operation));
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
    static bool valid_text_input(DialogueInput const& input) {
        if (input.observation_capture && input.source != DialogueSource::observation)
            return false;
        if (input.source == DialogueSource::observation &&
            (input.transient || input.human_body || input.text.empty() || !input.handoffs.empty() ||
             input.turn != input.message))
            return false;
        const bool valid_tools =
            input.tools_enabled
                ? ((!input.transient || bool(input.frozen_tools)) &&
                   (input.surface.policy.tool_choice == "auto" ||
                    input.surface.policy.tool_choice == "none") &&
                   (!input.frozen_tools || input.frozen_tools->unique_names))
                : (input.surface.policy.tool_choice == "none" && !input.frozen_tools);
        return valid_identity(input.turn) && valid_identity(input.message) &&
               valid_identity(input.response_id) && ir::valid_utf8(input.text) &&
               (!input.human_body ||
                (!input.transient && input.text.empty() &&
                 h::human_body_code(*input.human_body) != h::HumanBodyCode::invalid)) &&
               ir::valid_utf8(input.timestamp) && input.timeout_ms && valid_tools &&
               input.surface.suffix.empty() && input.surface.request_instructions.empty() &&
               !input.policy.persist && text_contributions(input.contributions);
    }
    DialogueStep side_result(SideStep result) {
        if (result.cache)
            observe_cache(std::move(*result.cache));
        if (result.accounting) {
            auto* turn = std::get_if<DialogueTurn>(&result.value);
            if (!turn)
                return fault(DialogueCode::invariant);
            observe_accounting(*turn, std::move(*result.accounting));
            if (turn->failure)
                turn->response = {};
        }
        return std::move(result.value);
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
                                                     m::ModelControlInput(std::move(query)));
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return std::move(*error);
        return std::get<DialogueWait>(std::move(operation));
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
        m::HostGenerationPolicyQuery policy{std::move(input.binding.endpoint),
                                            std::move(input.binding.digest),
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
            std::move(input.scope), std::move(input.system), std::move(input.user),
            input.binding.owner, std::move(policy), {0, 0, 0, 16, 0, 0, false, false, false, true});
        if (auto* error = std::get_if<h::TableOutcome>(&captured))
            return history_fault(*error);
        if (auto* error = std::get_if<pr::EpochFailure>(&captured))
            return fault(DialogueCode::prompt, *error);
        auto response = input.id + ":answer";
        return side_result(
            side_.begin(*model_, std::get<pr::TransientProjection>(std::move(captured)),
                        std::move(input.id), std::move(response), input.timeout_ms, false, false,
                        m::HumanGenerateKind::isolated_text, operation == TextOperation::measure));
    }
    DialogueStep begin_side(DialogueInput input) {
        if (!side_available() || side_.busy())
            return fault(DialogueCode::busy);
        if (!settings_bound_ || !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (!valid_text_input(input))
            return fault(DialogueCode::invalid);
        reset_offer_.reset();
        advice_.reset();
        input.surface.model_hint.reset();
        input.surface.logical_scope_id = "btw:" + input.turn;
        input.policy.request.level.reset();
        input.policy.request.selection = ir::ThinkingSelection::configured;
        input.policy.request.configured = {m::policy::Configured::unresolved, {}};
        load_personal_if_ready();
        if (input.epoch.cold() && personal_)
            personal_semantics::add_author(input.contributions, *personal_);
        auto captured = memory_->write([&](ColdMemory& state) {
            return pr::TransientProjection::capture(
                *state.records, *state.cut, std::move(input.epoch), std::move(input.contributions),
                std::move(input.message), std::move(input.text), std::move(input.policy),
                std::move(input.surface), input.limits, std::move(input.frozen_tools),
                turn_ && !turn_->report.memory_closed ? turn_->side_round_prefix
                                                      : ir::ActiveInput{});
        });
        if (auto* error = std::get_if<h::TableOutcome>(&captured))
            return history_fault(*error);
        if (auto* error = std::get_if<pr::EpochFailure>(&captured))
            return fault(DialogueCode::prompt, *error);
        return side_result(side_.begin(
            *model_, std::get<pr::TransientProjection>(std::move(captured)), std::move(input.turn),
            std::move(input.response_id), input.timeout_ms, input.stream, prompt_debug_));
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
        return side_result(side_.resume(*model_, ticket, std::move(results), cancel));
    }
    DialogueStep begin(DialogueInput input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (phase_.state() == S::Faulted && terminal_storage_fault_)
            return *terminal_storage_fault_;
        if (input.transient)
            return begin_side(std::move(input));
        if (side_.faulted() || phase_.state() != S::Ready || pending_ || paid_cancel_ || turn_)
            return fault(DialogueCode::busy);
        reset_offer_.reset();
        if (!available_ticket())
            return fault(DialogueCode::exhausted);
        if (settings_bound_ && !settings_observed_)
            return fault(DialogueCode::settings_unobserved);
        if (!valid_text_input(input))
            return fault(DialogueCode::invalid);
        if (input.human_body &&
            h::human_body_code(*input.human_body) == h::HumanBodyCode::requires_artifact_exposure)
            return history_fault(
                {h::TableCode::unsupported, "native human body requires artifact exposure"});
        auto actual = epoch();
        if (auto* error = std::get_if<DialogueFault>(&actual))
            return *error;
        if (!input.epoch.same(std::get<pr::EpochObservation>(actual)))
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
            input.policy.request.configured = {m::policy::Configured::unresolved, {}};
        }
        auto id = input.turn;
        turn_.emplace(Current{std::move(input), {std::move(id)}});
        turn_->prompt_debug = prompt_debug_;
        auto& turn = *turn_;
        auto opening = memory_->write([&](ColdMemory& state) {
            auto& table = *state.records;
            const bool observation = turn.input.source == DialogueSource::observation;
            h::IngressMessage body =
                turn.input.human_body
                    ? h::IngressMessage{h::IngressParts{turn.input.message,
                                                        std::move(*turn.input.human_body)}}
                    : h::IngressMessage{h::IngressText{
                          turn.input.message, std::move(turn.input.text),
                          turn.input.observation_capture
                              ? observation_metadata(turn.input.observation_capture).dump()
                              : "{}",
                          observation ? "runtime_context_artifact" : "user_request"}};
            turn.input.human_body.reset();
            // A source timestamp marks a human contribution in the conversation
            // projection. An internal observation has no human author.
            h::OpeningInput opening{
                "{}", std::move(body),
                observation ? std::nullopt : std::optional{turn.input.timestamp}, std::string{}};
            if (settings_bound_ && effort_route_) {
                auto current = state.cut->read();
                if (current.status != h::Status::ok || !current.stamp || !observed_effort_)
                    return h::TableContextPrepared{
                        {h::TableCode::stale, "missing opening effort snapshot"}};
                auto const& r = *effort_route_;
                std::vector<std::string> sources;
                for (auto const& [target, bases] : r.append_from)
                    if (target == *observed_effort_)
                        sources = bases;
                opening.effort = h::EffortPolicy{{r.model, r.shape, r.origin, r.endpoints},
                                                 current.stamp->incarnation,
                                                 current.stamp->generation,
                                                 *observed_effort_,
                                                 r.levels,
                                                 std::move(sources),
                                                 r.updates};
            }
            // Stage the inbox ledger before publishing either side. A restored
            // checkpoint can still owe an ACK for an already-present context.
            std::unique_ptr<p::memory_metadata::Owner> ledger;
            if (!turn.input.handoffs.empty()) {
                auto before = state.metadata->read();
                if (before.code != p::memory_metadata::Code::ok)
                    return h::TableContextPrepared{
                        {h::TableCode::stale, "background ledger unreadable"}};
                auto ids = std::move(before.background_ids);
                auto retained = ids.size();
                for (auto& item : turn.input.handoffs) {
                    if (std::binary_search(ids.begin(), ids.begin() + retained, item.id))
                        continue;
                    ids.push_back(item.id);
                    opening.handoffs.push_back(std::move(item));
                }
                if (!opening.handoffs.empty()) {
                    ledger = std::make_unique<p::memory_metadata::Owner>();
                    auto ready = ledger->replace(
                        {before.context_epoch, std::move(ids), std::move(before.receipts), {}});
                    if (ready.code != p::memory_metadata::Code::ok)
                        return h::TableContextPrepared{
                            {h::TableCode::schema, "invalid background ledger"}};
                }
            }
            auto prepared = table.prepare_opening(turn.input.turn, std::move(opening), false);
            if (prepared.outcome && !prepared.changed)
                prepared.outcome = {h::TableCode::duplicate, "dialogue opening already exists"};
            if (prepared.outcome) {
                prepared.outcome = table.publish(prepared.ticket);
                if (!prepared.outcome) {
                    auto aborted = table.abort(prepared.ticket);
                    if (!aborted)
                        turn.report.cleanup = history_fault(aborted);
                }
            }
            if (prepared.outcome && ledger)
                state.metadata = std::move(ledger);
            return prepared;
        });
        if (!opening.outcome)
            return fail_before_stream(history_fault(opening.outcome));
        if (turn.input.observation_capture)
            turn.captures.push_back(std::move(*turn.input.observation_capture));
        turn.record = true;
        turn.report.history_opened = true;
        turn.active = opening.token;
        if (!passive_modules_)
            return fail_before_stream(fault(DialogueCode::invariant));
        if (auto error = passive_modules_->record_user(turn.input.turn))
            return fail_before_stream(fault(DialogueCode::module_state, std::move(*error)));
        if (!available_ticket())
            return fail_before_stream(fault(DialogueCode::exhausted));
        if (!phase_.dispatch<E::RecordOpened>())
            return fail_before_stream(fault(DialogueCode::invariant));
        DialogueTicket ticket{session_, next_++, DialogueOperation::preflight};
        turn.completion = ticket;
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
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return opening_point<E::OpeningSaveRefused>(std::move(*error));
        }
        return std::get<DialogueWait>(std::move(operation));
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
        auto& turn = *turn_;
        turn.pending_input_tokens = pending_input_tokens;
        turn.manual_compact = manual_compact;
        turn.optional_compact = false;
        if (re_measure) {
            turn.ready.reset();
            turn.projection.reset();
            if (turn.stop || turn.report.cleanup)
                return request_close();
        } else {
            turn.completion.reset();
            if (next_round) {
                if (!phase_.dispatch<E::NextRound>())
                    return fail_before_stream(fault(DialogueCode::invariant));
                ++turn.round;
                turn.batch_round = false;
                turn.expected_calls.clear();
                turn.recorded_calls = 0;
                turn.tool_contexts.clear();
                turn.staged = {};
                turn.accepted = {};
                turn.report.extent = m::Extent::not_submitted;
                turn.report.joined.reset();
                turn.report.history_accepted = false;
            }
            if (turn.stop || turn.report.cleanup)
                return request_close();
            if (!phase_.dispatch<E::PrepareRecord>())
                return fail_before_stream(fault(DialogueCode::invariant));
        }
        turn.finalization_only |= finalization;
        if (!re_measure && turn.round == 0) {
            if (!passive_modules_)
                return fail_before_stream(fault(DialogueCode::invariant));
            auto observed = PassivePrompt::observe(*passive_modules_);
            if (auto* failed = std::get_if<PassiveModuleFault>(&observed))
                return fail_before_stream(fault(DialogueCode::module_state, std::move(*failed)));
            auto prepared = memory_->write([&](ColdMemory& state) -> pr::EpochResult {
                load_personal_if_ready();
                if (turn.input.epoch.cold() && personal_)
                    personal_semantics::add_author(turn.input.contributions, *personal_);
                pr::EpochInput input{turn.input.epoch,
                                     turn.input.turn,
                                     turn.input.boundary,
                                     turn.active,
                                     std::move(turn.input.contributions),
                                     turn.input.reminders};
                if (auto error = std::get<PassivePrompt>(std::move(observed))
                                     .contribute(*state.records, input))
                    return *error;
                auto value = pr::prepare_epoch(*state.records, *state.cut, std::move(input), false);
                if (auto* accepted = std::get_if<pr::EpochPrepared>(&value);
                    accepted && accepted->mutation.changed) {
                    if (auto error =
                            pr::validate_epoch(*state.records, *state.cut, accepted->observed,
                                               accepted->turn, accepted->active)) {
                        auto aborted = state.records->abort(accepted->mutation.ticket);
                        if (!aborted)
                            turn.report.cleanup = history_fault(aborted);
                        return *error;
                    }
                    auto published = state.records->publish(accepted->mutation.ticket);
                    if (!published) {
                        auto aborted = state.records->abort(accepted->mutation.ticket);
                        if (!aborted)
                            turn.report.cleanup = history_fault(aborted);
                        return pr::EpochFailure{pr::EpochCode::history, published};
                    }
                }
                return value;
            });
            if (auto* error = std::get_if<pr::EpochFailure>(&prepared))
                return fail_before_stream(fault(DialogueCode::prompt, *error));
            auto prompt = std::get<pr::EpochPrepared>(std::move(prepared));
            turn.active = prompt.mutation.token;
            turn.base_instructions = std::move(prompt.reminder);
        }
        turn.input.surface.request_instructions = turn.base_instructions;
        if (turn.finalization_only) {
            ir::Message directive{};
            directive.role = ir::Role::user;
            directive.message_id = turn.input.turn + "-finalization";
            directive.state = ir::State::complete;
            directive.semantic_kind = "runtime_context";
            directive.prompt_region = ir::Region::active_dynamic;
            directive.parts.emplace_back(ir::Text{finalization_directive_text});
            auto encoded = ir::encode_message(directive);
            if (std::holds_alternative<ir::Error>(encoded))
                return fail_before_stream(fault(DialogueCode::prompt));
            turn.input.surface.suffix =
                ir::Json::array({std::get<ir::Json>(std::move(encoded))}).dump();
        } else {
            turn.input.surface.suffix.clear();
        }
        return schedule_measure();
    }
    DialogueStep submit(DialogueTicket ticket) {
        return submit_ready(ticket);
    }
    DialogueStep accept(DialogueTicket ticket, bool finalization, std::string fallback_reply) {
        return accept_ready(ticket, finalization, std::move(fallback_reply));
    }
    DialogueStep transform(DialogueTicket ticket, std::string call_id, ToolTransform input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (!exact_completion(ticket, S::ToolBatch))
            return fault(DialogueCode::stale);
        auto& turn = *turn_;
        if (turn.transformed == ticket)
            return fault(DialogueCode::stale);
        if (!turn.batch_round || turn.recorded_calls >= turn.expected_calls.size() ||
            turn.expected_calls[turn.recorded_calls].call_id != call_id || !input.policy.valid() ||
            input.instruction.empty() || input.source.empty())
            return fault(DialogueCode::invalid);
        if (!side_available() || side_.busy())
            return fault(DialogueCode::busy);
        turn.transformed = ticket;
        auto scope =
            "transform:" + std::to_string(ticket.session) + ":" + std::to_string(ticket.sequence);
        auto captured = pr::TransientProjection::transform(
            scope, std::move(input.instruction), std::move(input.source),
            input.policy.output_tokens, input.policy.temperature, turn.input.policy,
            turn.input.limits);
        if (auto* error = std::get_if<h::TableOutcome>(&captured))
            return history_fault(*error);
        if (auto* error = std::get_if<pr::EpochFailure>(&captured))
            return fault(DialogueCode::prompt, *error);
        return side_result(side_.begin(*model_,
                                       std::get<pr::TransientProjection>(std::move(captured)),
                                       scope, scope + ":answer", turn.input.timeout_ms, false,
                                       false, m::HumanGenerateKind::tool_transform));
    }
    channel::ToolEcho tool_echo(DialogueToolRecorded receipt, std::string_view call_id,
                                std::string_view tag, std::uint64_t round,
                                std::uint64_t activity_id, std::string_view alias) const {
        if (!on_owner() || !exact_completion(receipt.ticket, S::ToolBatch) ||
            receipt.ticket.operation != DialogueOperation::record_tool)
            return {channel::EchoCode::stale};
        return memory_->read([&](ColdMemory const& memory) {
            channel::ToolEcho value{channel::EchoCode::stale};
            memory.records->visit_tool_result(
                turn_->input.turn, turn_->active, receipt.position, call_id,
                [&](ir::ToolResult const& result) {
                    value = channel::capture_echo(result, tag, round);
                    if (activity_id)
                        value.activity = execution::activity_finish(
                            activity_id, alias.empty() ? std::string_view(result.name) : alias,
                            result);
                });
            return value;
        });
    }
    DialogueStep record_tool_result(DialogueTicket ticket, std::string call_id,
                                    ir::AuthoredToolResult result, std::string timestamp,
                                    std::function<bool()> commit_delivery,
                                    std::optional<h::ToolSuccessHint> hint,
                                    std::vector<h::ToolContextBody> contexts) {
        auto error =
            publish_tool_ready(ticket, std::move(call_id), std::move(result), std::move(timestamp),
                               bool(commit_delivery), std::move(hint), std::move(contexts));
        if (error)
            return std::move(*error);
        return finish_tool_ready(ticket, !commit_delivery || commit_delivery());
    }
    std::optional<DialogueFault> publish_tool_result(DialogueTicket ticket, std::string id,
                                                     ir::AuthoredToolResult result,
                                                     std::string stamp, bool commit,
                                                     std::optional<h::ToolSuccessHint> hint,
                                                     std::vector<h::ToolContextBody> contexts) {
        return publish_tool_ready(ticket, std::move(id), std::move(result), std::move(stamp),
                                  commit, std::move(hint), std::move(contexts));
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
            if (auto* failed = std::get_if<DialogueFault>(&modules))
                return round_point<E::RoundSaveRefused>(std::move(*failed));
            auto captured = std::get<PassiveCheckpointCapture>(std::move(modules));
            auto receipt = memory_->write([&](ColdMemory& state) {
                return journal_->begin_round_save_queued(state, "round", std::move(captured.values),
                                                         false, std::move(captured.snapshots));
            });
            if (receipt.code == MemoryCheckpointCode::ok && receipt.queued)
                return round_point<E::QueueRound>(DialogueRoundQueued{});
            if (receipt.code != MemoryCheckpointCode::ok)
                return round_point<E::RoundSaveRefused>(fault(DialogueCode::storage, receipt));
        }
        auto operation = begin_point_save<E::SaveRound>(DialogueOperation::save_round, "round");
        if (auto* error = std::get_if<DialogueFault>(&operation)) {
            if (pending_)
                return fault(DialogueCode::invariant);
            return round_point<E::RoundSaveRefused>(std::move(*error));
        }
        return std::get<DialogueWait>(std::move(operation));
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
        h::InterjectionAppend input{{}, at_fence, std::move(timestamp), turn_->input.turn};
        input.members.reserve(values.size());
        std::optional<h::ContextAppend> observation;
        for (auto& value : values) {
            if (!valid_identity(value.message) || !ir::valid_utf8(value.text) ||
                !ir::valid_utf8(value.timestamp))
                return fault(DialogueCode::invalid);
            if (value.observation) {
                if (!at_fence || values.size() != 1 || value.text.empty())
                    return fault(DialogueCode::invalid);
                ir::Json payload = {{"role", "user"},
                                    {"parts", ir::Json::array({{{"kind", "text"},
                                                                {"text", std::move(value.text)}}})},
                                    {"state", "complete"},
                                    {"message_id", std::move(value.message)},
                                    {"semantic_kind", "runtime_context_artifact"},
                                    {"prompt_region", "active_history"},
                                    {"metadata", observation_metadata(value.capture)},
                                    {"replay", nullptr}};
                observation.emplace(h::ContextAppend{h::ContextAppendKind::user,
                                                     {{payload.dump()}},
                                                     {},
                                                     {},
                                                     "null",
                                                     std::move(value.timestamp)});
            } else
                input.members.emplace_back(h::InterjectionMember{
                    h::IngressText{std::move(value.message), std::move(value.text), "{}",
                                   "user_request"},
                    std::move(value.timestamp)});
        }
        auto result = memory_->write([&](ColdMemory& memory) {
            auto prepared = observation
                                ? memory.records->prepare_context(turn_->input.turn,
                                                                  std::move(*observation), false)
                                : memory.records->prepare_interjection(turn_->input.turn,
                                                                       std::move(input), false);
            if (prepared.outcome && prepared.changed) {
                prepared.outcome = memory.records->publish(prepared.ticket);
                if (!prepared.outcome) {
                    auto aborted = memory.records->abort(prepared.ticket);
                    if (!aborted)
                        turn_->report.cleanup = history_fault(aborted);
                }
            }
            return prepared;
        });
        if (!result.outcome)
            return history_fault(result.outcome);
        if (result.changed) {
            if (observation && values.front().capture)
                turn_->captures.push_back(std::move(*values.front().capture));
            turn_->active = result.token;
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
            model_operation<E::Control>(DialogueOperation::paid_heartbeat, std::move(input));
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return std::move(*error);
        paid_key_.emplace(std::move(key));
        return std::get<DialogueWait>(std::move(operation));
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
        auto opened =
            model_->begin_native_async(m::ModelAsyncInput(m::ModelControlInput(std::move(query))));
        if (opened.status)
            tool_capture_ = opened.ticket;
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
            if (auto* endpoint = std::get_if<m::HostTextEndpointReceipt>(control))
                return {taken.status, std::move(*endpoint)};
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
        auto opened = model_->begin_native_async(m::ModelAsyncInput(std::move(input)));
        if (opened.status)
            paid_cancel_ = opened.ticket;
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
        if (auto* value = std::get_if<m::PaidHeartbeatCancelReceipt>(&*taken.value))
            return {taken.status, std::move(*value)};
        return {{m::PollCode::refused}};
    }
    DialogueStep control(DialogueControlInput input) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.busy() || side_.faulted() || phase_.state() != S::Ready || pending_ || turn_ ||
            paid_cancel_)
            return fault(DialogueCode::busy);
        if (auto* cache = std::get_if<m::cache_configuration::Command>(&input)) {
            if (!settings_bound_)
                return fault(DialogueCode::settings_unobserved);
            auto operation = model_operation<E::Control>(DialogueOperation::control,
                                                         m::ModelControlInput(std::move(*cache)));
            if (auto* error = std::get_if<DialogueFault>(&operation))
                return std::move(*error);
            return std::get<DialogueWait>(std::move(operation));
        }
        reset_offer_.reset();
        if (auto* confirm = std::get_if<DialogueConfirmSelection>(&input);
            confirm && advice_ && advice_->ticket == confirm->advice && advice_->handoff)
            return confirm_handoff(std::move(*confirm));
        std::optional<SwitchIntent> proposal;
        auto translated = std::visit(
            [&](auto value) -> std::variant<m::ModelControlInput, DialogueFault> {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, m::settings::Configure>) {
                    if (settings_bound_ || value.path.empty())
                        return fault(DialogueCode::invalid);
                    return m::ModelControlInput(std::move(value));
                } else if constexpr (std::is_same_v<T, m::HostCatalogueViewQuery> ||
                                     std::is_same_v<T, m::HostCatalogueRouteQuery>) {
                    return m::ModelControlInput(std::move(value));
                } else {
                    if (!settings_bound_)
                        return fault(DialogueCode::settings_unobserved);
                    if constexpr (std::is_same_v<T, m::HostCatalogueSettingsQuery>) {
                        return m::ModelControlInput(std::move(value));
                    } else {
                        if (!settings_observed_)
                            return fault(DialogueCode::settings_unobserved);
                        if constexpr (std::is_same_v<T, DialogueCatalogueRefreshRequest>) {
                            // The prior capture proved the current selection, including
                            // absence. An empty identity is not permission to select one.
                            return m::ModelControlInput(m::HostCatalogueRefreshQuery{
                                std::move(value.candidate), observed_active_.value_or("")});
                        } else if constexpr (std::is_same_v<T, DialogueConfirmSelection>) {
                            if (!advice_ || value.advice != advice_->ticket || advice_->handoff)
                                return fault(DialogueCode::advice_required);
                            if (!valid_identity(value.timestamp))
                                return fault(DialogueCode::invalid);
                            return m::ModelControlInput(m::HostBoundSelectionCommit{
                                advice_->proposal, std::move(value.timestamp)});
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
                            value.policy.level = level;
                            value.policy.selection = ir::ThinkingSelection::configured;
                            value.policy.configured = {m::policy::Configured::unresolved, {}};
                            proposal = SwitchIntent{value, observed_active_};
                            m::HostGenerationPolicyQuery query{value.endpoint,
                                                               value.digest,
                                                               value.generation,
                                                               std::move(value.policy),
                                                               {},
                                                               false,
                                                               ""};
                            auto captured = memory_->write([&](ColdMemory& state) {
                                return pr::capture_switch(*state.records, *state.cut,
                                                          {std::move(query),
                                                           std::move(value.surface), value.limits,
                                                           std::move(value.fixed_if_cold)});
                            });
                            if (auto* error = std::get_if<h::TableOutcome>(&captured))
                                return history_fault(*error);
                            if (auto* error = std::get_if<pr::EpochFailure>(&captured))
                                return fault(DialogueCode::prompt, *error);
                            return m::ModelControlInput(
                                std::get<m::HostCatalogueSwitchQuery>(std::move(captured)));
                        } else
                            return m::ModelControlInput(std::move(value));
                    }
                }
            },
            std::move(input));
        if (auto* error = std::get_if<DialogueFault>(&translated))
            return std::move(*error);
        auto operation = model_operation<E::Control>(
            DialogueOperation::control, std::get<m::ModelControlInput>(std::move(translated)));
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return std::move(*error);
        // Any admitted control supersedes earlier advice. A refused queue
        // admission does not consume the prior human confirmation token.
        advice_.reset();
        pending_proposal_ = std::move(proposal);
        return std::get<DialogueWait>(std::move(operation));
    }
    // This transaction originates only from the exact human confirmation
    // of a previously measured target. The old model stays selected
    // throughout portable compaction; only fresh post-commit advice may
    // grant the existing model-selection CAS.
    DialogueStep finish_handoff(bool healthy, std::optional<DialogueFault> error = {}) {
        if (!handoff_ || pending_)
            return fault(DialogueCode::invariant);
        auto report = std::move(handoff_->report);
        if (error)
            report.failure = std::move(error);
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
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return std::move(*error);
        auto permit = std::move(*advice_);
        advice_.reset();
        handoff_.emplace(HandoffCurrent{std::move(permit.proposal), std::move(*permit.handoff),
                                        permit.history_budget, std::move(confirmation.timestamp),
                                        std::move(*confirmation.handoff)});
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep handoff_checked(m::HostCatalogueSettingsReceipt value) {
        auto& handoff = *handoff_;
        if (value.code != m::HostCatalogCode::ok || !value.setting.storage || !value.setting.view ||
            value.setting.rejected_declaration ||
            value.setting.view->active != handoff.proposal.expected_active ||
            value.setting.view->observed != handoff.proposal.expected_active) {
            settings_observed_ = false;
            observed_active_.reset();
            return finish_handoff(true, fault(DialogueCode::stale));
        }
        using Capture =
            std::variant<std::pair<pr::CompactProjection, ir::MessageBatch>, DialogueFault>;
        auto captured = memory_->read([&](ColdMemory const& state) -> Capture {
            auto observed = pr::observe_epoch(*state.records, *state.cut);
            if (auto* error = std::get_if<pr::EpochFailure>(&observed))
                return fault(DialogueCode::prompt, *error);
            auto epoch = std::get<pr::EpochObservation>(std::move(observed));
            ir::MessageBatch fixed;
            if (epoch.cold()) {
                if (!handoff.request.fixed_if_cold || !*handoff.request.fixed_if_cold)
                    return fault(DialogueCode::invalid);
                fixed = *handoff.request.fixed_if_cold;
            } else {
                auto pinned = state.records->preamble_batch(epoch.epoch, epoch.preamble);
                if (!pinned.outcome)
                    return history_fault(pinned.outcome);
                if (!pinned.wire)
                    return fault(DialogueCode::history);
                fixed = std::move(pinned.wire);
            }
            auto source = pr::capture_compact_projection(
                *state.records, *state.cut,
                epoch.cold() ? std::optional<ir::MessageBatch>{fixed} : std::nullopt, true,
                handoff.options.next_authors);
            if (auto* error = std::get_if<h::TableOutcome>(&source))
                return history_fault(*error);
            if (auto* error = std::get_if<pr::EpochFailure>(&source))
                return fault(DialogueCode::prompt, *error);
            return std::pair{std::get<pr::CompactProjection>(std::move(source)), std::move(fixed)};
        });
        if (auto* error = std::get_if<DialogueFault>(&captured))
            return finish_handoff(true, std::move(*error));
        auto [source, fixed] =
            std::get<std::pair<pr::CompactProjection, ir::MessageBatch>>(std::move(captured));
        handoff.fixed = std::move(fixed);
        auto step = start_compact({handoff.options.run,
                                   handoff.timestamp,
                                   handoff.options.timezone,
                                   handoff.proposal.target.generation,
                                   handoff.request.policy,
                                   handoff.request.limits,
                                   handoff.options.timeout_ms,
                                   std::move(handoff.options.next_authors),
                                   handoff.options.memory_proposals,
                                   {},
                                   handoff.options.frozen_tools,
                                   handoff.options.tool_choice},
                                  std::move(source));
        if (auto* error = std::get_if<DialogueFault>(&step))
            return finish_handoff(true, std::move(*error));
        return step;
    }
    DialogueStep reassess_handoff() {
        auto& handoff = *handoff_;
        auto const& request = handoff.request;
        m::HostGenerationPolicyQuery query{
            request.endpoint, request.digest, request.generation, request.policy, {}, false, ""};
        auto captured = memory_->write([&](ColdMemory& state) -> pr::SwitchProjection {
            auto observed = pr::observe_epoch(*state.records, *state.cut);
            if (auto* failure = std::get_if<pr::EpochFailure>(&observed))
                return *failure;
            auto cold = std::get<pr::EpochObservation>(observed).cold();
            return pr::capture_switch(
                *state.records, *state.cut,
                {std::move(query), request.surface, request.limits,
                 cold ? std::optional<ir::MessageBatch>{handoff.fixed} : std::nullopt});
        });
        if (auto* error = std::get_if<h::TableOutcome>(&captured))
            return finish_handoff(true, history_fault(*error));
        if (auto* error = std::get_if<pr::EpochFailure>(&captured))
            return finish_handoff(true, fault(DialogueCode::prompt, *error));
        auto operation = model_operation<E::AdviseHandoff>(
            DialogueOperation::handoff_advice,
            m::ModelControlInput(std::get<m::HostCatalogueSwitchQuery>(std::move(captured))));
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return finish_handoff(true, std::move(*error));
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep handoff_advised(m::HostCatalogueSwitchReceipt value) {
        auto& handoff = *handoff_;
        handoff.report.reassessment.emplace(std::move(value));
        auto const& receipt = *handoff.report.reassessment;
        auto level = m::policy::level_index(handoff.proposal.level);
        if (receipt.admission.code != m::HostCatalogCode::ok || !receipt.admission.storage ||
            receipt.admission.result.decision.code != m::policy::Code::ok ||
            !receipt.admission.replay_pin || !receipt.assessment ||
            receipt.assessment->code != m::budget::Code::ok ||
            !receipt.assessment->advice.fixed_fits || receipt.assessment->advice.compact_required ||
            !level || receipt.admission.result.decision.level != level)
            return finish_handoff(true, fault(DialogueCode::advice_required));
        auto const& target = receipt.admission.replay_pin->policy().catalog;
        auto const& wanted = handoff.proposal.target;
        if (!target || target->owner != wanted.owner || target->generation != wanted.generation ||
            target->endpoint != wanted.endpoint || target->digest != wanted.digest)
            return finish_handoff(true, fault(DialogueCode::stale));
        auto operation = model_operation<E::SelectHandoff>(
            DialogueOperation::handoff_select,
            m::ModelControlInput(m::HostBoundSelectionCommit{handoff.proposal, handoff.timestamp}));
        if (auto* error = std::get_if<DialogueFault>(&operation))
            return finish_handoff(true, std::move(*error));
        return std::get<DialogueWait>(std::move(operation));
    }
    DialogueStep handoff_selected(m::HostSelectionReceipt value) {
        observe_selection(value);
        handoff_->report.selection.emplace(std::move(value));
        return finish_handoff(true, settings_observed_
                                        ? std::nullopt
                                        : std::optional<DialogueFault>{fault(DialogueCode::model)});
    }
    void observe_selection(m::HostSelectionReceipt const& selected) {
        settings_observed_ = selected.code == m::HostSelectionCode::ok && !selected.ticket &&
                             selected.access_settled && selected.keepalive_cleared &&
                             selected.transport_retired && selected.settings_committed &&
                             selected.published && selected.setting.storage &&
                             selected.setting.storage.extent == m::settings::Extent::committed &&
                             selected.setting.view;
        observed_active_ = settings_observed_ ? selected.setting.view->observed : std::nullopt;
        observed_effort_ = settings_observed_
                               ? std::optional<std::string>(selected.setting.view->effort)
                               : std::nullopt;
        effort_route_ = settings_observed_ ? selected.setting.view->route : std::nullopt;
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
            observed_active_ = settings_observed_ ? captured->setting.view->observed : std::nullopt;
            observed_effort_ = settings_observed_ && captured->setting.view->active
                                   ? std::optional<std::string>(captured->setting.view->effort)
                                   : std::nullopt;
            effort_route_ = settings_observed_ ? captured->setting.view->route : std::nullopt;
        } else if (auto* effort = std::get_if<m::HostCatalogueEffortReceipt>(&result)) {
            if ((effort->code == m::HostCatalogCode::ok &&
                 (!effort->setting.storage ||
                  effort->setting.storage.extent != m::settings::Extent::committed)) ||
                effort->setting.storage.extent == m::settings::Extent::unknown)
                settings_observed_ = false;
            if (settings_observed_ && effort->code == m::HostCatalogCode::ok) {
                if (effort->setting.view && effort->setting.view->active == observed_active_ &&
                    effort->setting.view->observed == observed_active_)
                    observed_effort_ = effort->setting.view->effort;
                else
                    observed_effort_.reset();
            }
        } else if (auto* effort = std::get_if<m::HostCatalogueEffortReadReceipt>(&result)) {
            if (!effort->storage)
                settings_observed_ = false;
            else if (settings_observed_ && effort->code == m::HostCatalogCode::ok &&
                     observed_active_) {
                for (auto const& entry : effort->entries)
                    if (entry.endpoint == *observed_active_)
                        observed_effort_ = entry.effective;
            }
        } else if (auto* refreshed = std::get_if<m::HostCatalogueRefreshReceipt>(&result)) {
            if (refreshed->published) {
                public_summaries_.reset();
                if (refreshed->catalogue)
                    if (auto* receipt = std::get_if<m::HostCatalogReceipt>(&*refreshed->catalogue);
                        receipt && receipt->generation == refreshed->generation)
                        observe_catalogue(*receipt);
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
                observed_effort_ = refreshed->selection->active
                                       ? std::optional<std::string>(refreshed->selection->effort)
                                       : std::nullopt;
                effort_route_ = refreshed->selection->route;
            }
        } else if (auto* selected = std::get_if<m::HostSelectionReceipt>(&result)) {
            // Preserve the actual model/settings commit receipt.
            observe_selection(*selected);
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
                auto const& proposal = *pending_proposal_;
                auto const& policy = assessed->admission.replay_pin->policy();
                auto const& target = policy.target;
                auto level = m::policy::level_index(proposal.request.level);
                if (target.endpoint != proposal.request.endpoint || !policy.catalog ||
                    policy.catalog->endpoint != proposal.request.endpoint ||
                    policy.catalog->generation != proposal.request.generation ||
                    policy.catalog->digest != proposal.request.digest || !level ||
                    assessed->admission.result.decision.level != level)
                    refusal = fault(DialogueCode::invalid);
                else if (assessed->assessment->advice.fixed_fits) {
                    auto selection = m::HostBoundSelectionPrepare{
                        *policy.catalog, proposal.expected_active, proposal.request.level};
                    if (!assessed->assessment->advice.compact_required) {
                        confirmable = true;
                        advice_.emplace(AdvicePermit{ticket, std::move(selection)});
                    } else if (proposal.expected_active &&
                               *proposal.expected_active != proposal.request.endpoint) {
                        compact_confirmable = true;
                        advice_.emplace(AdvicePermit{ticket, std::move(selection), proposal.request,
                                                     assessed->assessment->advice.history_budget});
                    }
                }
            }
        }
        pending_proposal_.reset();
        if (!phase_.dispatch<E::Finish>())
            return fault(DialogueCode::invariant);
        return DialogueControlReceipt{ticket,
                                      std::move(result),
                                      confirmable,
                                      std::move(refusal),
                                      compact_confirmable,
                                      std::move(advice_target)};
    }
    bool side_waiting(DialogueTicket ticket, int fd) const noexcept {
        return on_owner() && side_.waiting(ticket, fd);
    }
    DialogueStep advance(DialogueTicket ticket) {
        if (!on_owner())
            return fault(DialogueCode::wrong_owner);
        if (side_.owns(ticket))
            return model_ ? side_result(side_.advance(*model_, ticket))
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
                return reset_joined(std::move(value));
            }
            if (ticket.operation == DialogueOperation::restore) {
                auto value = journal_->take_restore(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return restored(std::move(value));
            }
            if (ticket.operation == DialogueOperation::restore_save) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return restored_active_saved(std::move(value));
            }
            if (ticket.operation == DialogueOperation::restore_reconcile) {
                auto value = journal_->take_archive_reconcile(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return restore_reconciled(std::move(value));
            }
            if (ticket.operation == DialogueOperation::compact_archive) {
                auto value = journal_->take_compact_archive(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return compact_archived(std::move(value));
            }
            if (ticket.operation == DialogueOperation::compact_save) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return compact_saved(std::move(value));
            }
            if (ticket.operation == DialogueOperation::compact_reconcile) {
                auto value = journal_->take_archive_reconcile(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return compact_reconciled(std::move(value));
            }
            if (ticket.operation == DialogueOperation::save_opening) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return opening_saved(std::move(value));
            }
            if (ticket.operation == DialogueOperation::save_round) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return round_saved(std::move(value));
            }
            if (ticket.operation == DialogueOperation::round_flush) {
                auto value = journal_->take_round_flush(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return round_flushed(std::move(value));
            }
            if (ticket.operation == DialogueOperation::save) {
                auto value = take_checkpoint(*local);
                if (!value.ready)
                    return value.transport.ok()
                               ? DialogueStep(pending_->wait)
                               : DialogueStep(fault(DialogueCode::storage, value.transport));
                pending_.reset();
                return saved(std::move(value));
            }
            return fault(DialogueCode::invariant);
        }
        auto value = model_->take_native_async(std::get<m::ModelAsyncTicket>(pending_->local));
        if (!value.status)
            return fault(DialogueCode::model, value.status); // exact pending credit remains
        if (!value.value)
            return pending_->wait;
        pending_.reset();
        auto& result = *value.value;
        switch (ticket.operation) {
        case DialogueOperation::handoff_check:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (auto* item = std::get_if<m::HostCatalogueSettingsReceipt>(control))
                    return handoff_checked(std::move(*item));
            break;
        case DialogueOperation::handoff_advice:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (auto* item = std::get_if<m::HostCatalogueSwitchReceipt>(control))
                    return handoff_advised(std::move(*item));
            break;
        case DialogueOperation::handoff_select:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (auto* item = std::get_if<m::HostSelectionReceipt>(control))
                    return handoff_selected(std::move(*item));
            break;
        case DialogueOperation::compact_binding:
            if (auto* control = std::get_if<m::ModelControlResult>(&result))
                if (auto* item = std::get_if<m::HostCatalogueBindingReceipt>(control))
                    return compact_bound(std::move(*item));
            break;
        case DialogueOperation::compact_prepare:
            if (auto* item = std::get_if<m::HostCataloguePrepared>(&result))
                return compact_prepared(std::move(*item));
            break;
        case DialogueOperation::compact_open:
            if (auto* item = std::get_if<m::HostGenerateResult>(&result))
                return compact_opened(std::move(*item));
            break;
        case DialogueOperation::compact_observe:
            if (auto* item = std::get_if<m::Observed>(&result))
                return compact_observed(std::move(*item));
            break;
        case DialogueOperation::compact_join:
            if (auto* item = std::get_if<m::HumanCloseReceipt>(&result))
                return compact_joined(std::move(*item));
            break;
        case DialogueOperation::opaque_drive:
            if (auto* item = std::get_if<m::CompactProgramResult>(&result))
                return opaque_driven(std::move(*item));
            break;
        case DialogueOperation::opaque_observe:
            if (auto* item = std::get_if<m::Observed>(&result))
                return opaque_observed(std::move(*item));
            break;
        case DialogueOperation::opaque_join:
            if (auto* item = std::get_if<m::HumanCloseReceipt>(&result))
                return opaque_accounted(std::move(*item));
            if (auto* item = std::get_if<m::CloseResult>(&result);
                item && compact_ && !compact_->opaque_carrier_submit)
                return opaque_joined(std::move(*item));
            break;
        case DialogueOperation::opaque_finish:
            if (auto* item = std::get_if<m::compact::FailureDisposition>(&result))
                return opaque_finished(*item);
            break;
        case DialogueOperation::prepare:
            if (auto* item = std::get_if<m::HostCataloguePrepared>(&result))
                return prepared(std::move(*item));
            break;
        case DialogueOperation::count_open:
            if (auto* item = std::get_if<m::HostBudgetOpening>(&result))
                return count_opened(std::move(*item));
            break;
        case DialogueOperation::count_observe:
            if (auto* item = std::get_if<m::Observed>(&result))
                return count_observed(std::move(*item));
            break;
        case DialogueOperation::count_join:
            if (auto* item = std::get_if<m::CloseResult>(&result))
                return count_joined(std::move(*item));
            break;
        case DialogueOperation::open:
            if (auto* item = std::get_if<m::HostGenerateResult>(&result))
                return opened(std::move(*item));
            break;
        case DialogueOperation::observe:
            if (auto* item = std::get_if<m::Observed>(&result))
                return observed(std::move(*item));
            break;
        case DialogueOperation::join:
            if (auto* item = std::get_if<m::HumanCloseReceipt>(&result))
                return joined(std::move(*item));
            break;
        case DialogueOperation::retire_cache:
            if (auto* item = std::get_if<m::CacheRetireResult>(&result))
                return cache_retired(std::move(*item));
            break;
        case DialogueOperation::paid_heartbeat:
            paid_key_.reset();
            if (auto* item = std::get_if<m::PaidHeartbeatReceipt>(&result)) {
                if (item->accounting_observation) {
                    auto code = usage_observed_.accept(std::move(*item->accounting_observation));
                    item->accounting_observation.reset();
                    if (code != m::usage::Code::ok)
                        std::fputs("native paid cache usage observation unconfirmed\n", stderr);
                }
                if (!phase_.dispatch<E::Finish>())
                    return fault(DialogueCode::invariant);
                return std::move(*item);
            }
            break;
        case DialogueOperation::control:
            if (auto* item = std::get_if<m::ModelControlResult>(&result))
                return controlled(ticket, std::move(*item));
            break;
        default:
            break;
        }
        // An impossible receipt alternative is never treated as a successful
        // completion or an admission to send again.
        if (compact_) {
            compact_->report.cleanup = fault(DialogueCode::invariant);
            return finish_compact(false);
        }
        if (handoff_)
            return finish_handoff(false, fault(DialogueCode::invariant));
        if (turn_) {
            turn_->report.cleanup = fault(DialogueCode::invariant);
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
            return {false, std::move(*refused)};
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
    : impl_(std::make_unique<Impl>(std::move(root), std::move(key), std::move(descriptors),
                                   capacity)) {}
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
    return impl_->configure(std::move(input));
}
std::variant<m::HostPersistedCatalogueReceipt, DialogueFault>
DialogueOwner::configure_persisted(m::HostPersistedCatalogueQuery input) {
    return impl_->configure_persisted(std::move(input));
}
std::variant<m::CloseResult, DialogueFault>
DialogueOwner::configure_secret_store(security::SecretStoreSetup input) {
    return impl_->configure_secret_store(std::move(input));
}
std::variant<pr::EpochObservation, DialogueFault> DialogueOwner::epoch() {
    return impl_->epoch();
}
std::variant<pr::EpochObservation, DialogueFault> DialogueOwner::side_epoch() {
    return impl_->side_epoch();
}
std::variant<pr::CompactProjection, DialogueFault> DialogueOwner::capture_compact() {
    return impl_->capture_compact();
}
DialogueStep DialogueOwner::compact(DialogueCompactInput input) {
    return impl_->compact(std::move(input));
}
DialogueHotCancel DialogueOwner::cancel_hot_compact(m::budget::PaidHotCompact value) {
    return impl_->cancel_hot_compact(std::move(value));
}
DialogueStep DialogueOwner::compact_active(DialogueTicket ticket, DialogueCompactInput input) {
    return impl_->compact_active(ticket, std::move(input));
}
DialogueStep DialogueOwner::refuse_active_compact(DialogueTicket ticket, DialogueFault error) {
    return impl_->refuse_active_compact(ticket, std::move(error));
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
    return impl_->reset(std::move(input));
}
std::optional<bool> DialogueOwner::prompt_log(std::optional<bool> setting) {
    return impl_->prompt_log(setting);
}
DialogueStep DialogueOwner::capture_text_endpoint(model::HostTextEndpointQuery query) {
    return impl_->capture_text_endpoint(std::move(query));
}
DialogueStep DialogueOwner::isolated_text(IsolatedText input, TextOperation operation) {
    return impl_->isolated_text(std::move(input), operation);
}
DialogueStep DialogueOwner::resume_side(DialogueTicket ticket,
                                        std::vector<ir::AuthoredToolResult> results, bool cancel) {
    return impl_->resume_side(ticket, std::move(results), cancel);
}
DialogueStep DialogueOwner::begin(DialogueInput input) {
    return impl_->begin(std::move(input));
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
    return impl_->accept(ticket, finalization, std::move(fallback_reply));
}
DialogueStep DialogueOwner::transform(DialogueTicket ticket, std::string call_id,
                                      ToolTransform input) {
    return impl_->transform(ticket, std::move(call_id), std::move(input));
}
DialogueStep DialogueOwner::record_tool_result(DialogueTicket ticket, std::string call_id,
                                               ir::AuthoredToolResult result, std::string timestamp,
                                               std::function<bool()> commit_delivery,
                                               std::optional<h::ToolSuccessHint> hint,
                                               std::vector<h::ToolContextBody> contexts) {
    return impl_->record_tool_result(ticket, std::move(call_id), std::move(result),
                                     std::move(timestamp), std::move(commit_delivery),
                                     std::move(hint), std::move(contexts));
}
std::optional<DialogueFault> DialogueOwner::publish_tool_result(
    DialogueTicket ticket, std::string id, ir::AuthoredToolResult result, std::string stamp,
    bool commit, std::optional<h::ToolSuccessHint> hint, std::vector<h::ToolContextBody> contexts) {
    return impl_->publish_tool_result(ticket, std::move(id), std::move(result), std::move(stamp),
                                      commit, std::move(hint), std::move(contexts));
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
    return impl_->control(std::move(input));
}
DialogueStep DialogueOwner::paid_heartbeat(m::PaidHeartbeat value) {
    return impl_->paid_heartbeat(std::move(value));
}
m::ModelAsyncOpened DialogueOwner::begin_tool_capture(m::HostTextEndpointQuery query) {
    return impl_->begin_tool_capture(std::move(query));
}
ToolCaptureTaken DialogueOwner::take_tool_capture(m::ModelAsyncTicket ticket) {
    return impl_->take_tool_capture(ticket);
}
m::ModelAsyncOpened DialogueOwner::begin_paid_cancel(m::PaidHeartbeatCancel value) {
    return impl_->begin_paid_cancel(std::move(value));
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
    return impl_->clarify(ticket, std::move(values), std::move(timestamp));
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
