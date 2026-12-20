#pragma once
#include "snapshot_file_awaitable.hpp"
#define SM_DEF "snapshot_capture_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::snapshots::files {
struct CaptureMachine final : jacquard::SnapshotCapturePhase::Machine<CaptureMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, CaptureMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(CaptureMachine::validate_rulebook());
struct CaptureNumber {
    std::uint64_t value = 0;
    auto operator<=>(CaptureNumber const&) const = default;
};
struct WorkNumber {
    std::uint64_t value = 0;
    auto operator<=>(WorkNumber const&) const = default;
};
enum class CaptureCode {
    ok,
    invalid,
    stale,
    busy,
    full,
    closed,
    overflow,
    file_failure,
    submission_refused,
    cancelled,
    flow_failure,
    publication_refused,
    invariant
};
enum class CaptureOperation { open, append, finish, abort };
struct CaptureRequest {
    PendingKey pending;
    std::string coverage;
};
struct AppendBytes {
    std::string bytes;
};
struct AppendStreams {
    std::vector<StreamRange> streams;
};
struct Finalize {};
struct Abandon {};
using CaptureCommand = std::variant<AppendBytes, AppendStreams, Finalize, Abandon>;
struct CaptureReply {
    CaptureCode code;
    CaptureNumber number{};
    bool active = false, physical_published = false;
    WorkExtent extent = WorkExtent::not_submitted;
    Failure failure{};
    int backend_status = 0;
    Code publication = Code::ok;
    std::optional<FlowFailure::Kind> flow_failure{};
    std::optional<Ref> reference{};
};
struct WorkPlan {
    CaptureCode code;
    CaptureNumber number{};
    WorkNumber ticket{};
    std::optional<Operation> operation{};
};
struct Joined {
    CaptureReply reply;
    LedgerNumber ledger{};
    PendingKey pending{};
    // True only when the generated lifetime becomes terminal and its
    // persistent admission credit must be returned.
    bool release_lifetime = false;
    std::optional<Ref> publish{};
};
class CaptureSlot {
    LedgerNumber ledger_;
    PendingKey pending_;
    CaptureMachine phase_;
    CaptureOperation active_ = CaptureOperation::open;
    WorkNumber active_work_{1};
    Writer writer_;

    [[nodiscard]] Joined close(CaptureReply reply, std::optional<Ref> publish = {}) {
        if (!phase_.dispatch<CaptureMachine::Event::Complete>()) {
            reply.code = CaptureCode::invariant;
            return {std::move(reply), ledger_, {}, false, {}};
        }
        return {std::move(reply), ledger_, std::move(pending_), true, std::move(publish)};
    }

  public:
    CaptureSlot(LedgerNumber ledger, PendingKey pending)
        : ledger_(ledger), pending_(std::move(pending)) {}
    [[nodiscard]] LedgerNumber ledger() const noexcept {
        return ledger_;
    }
    [[nodiscard]] bool ready() const noexcept {
        return phase_.state() == CaptureMachine::State::Ready;
    }
    [[nodiscard]] WorkPlan take(CaptureNumber number, CaptureCommand command) {
        if (!ready())
            return {CaptureCode::busy, number};
        if (active_work_.value == std::numeric_limits<std::uint64_t>::max())
            return {CaptureCode::overflow, number};
        if (!writer_ || !phase_.dispatch<CaptureMachine::Event::StartWork>())
            return {CaptureCode::invariant, number};
        ++active_work_.value;
        return std::visit(
            [&](auto value) -> WorkPlan {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, AppendBytes>) {
                    active_ = CaptureOperation::append;
                    return {CaptureCode::ok, number, active_work_,
                            AppendJob{std::move(writer_), std::move(value.bytes)}};
                } else if constexpr (std::is_same_v<T, AppendStreams>) {
                    active_ = CaptureOperation::append;
                    return {CaptureCode::ok, number, active_work_,
                            AppendStreamsJob{std::move(writer_), std::move(value.streams)}};
                } else if constexpr (std::is_same_v<T, Finalize>) {
                    active_ = CaptureOperation::finish;
                    return {CaptureCode::ok, number, active_work_, FinishJob{std::move(writer_)}};
                } else {
                    active_ = CaptureOperation::abort;
                    return {CaptureCode::ok, number, active_work_, AbortJob{std::move(writer_)}};
                }
            },
            std::move(command));
    }
    [[nodiscard]] Joined settle(CaptureNumber number, WorkNumber ticket, Completion completion) {
        CaptureReply reply{CaptureCode::ok,
                           number,
                           false,
                           completion.reference.has_value(),
                           completion.extent,
                           completion.failure,
                           completion.backend_status};
        bool opening = phase_.state() == CaptureMachine::State::Opening;
        bool working = phase_.state() == CaptureMachine::State::Working;
        if ((!opening && !working) || ticket != active_work_)
            return {{CaptureCode::stale, number, ready()}};
        if (completion.extent != WorkExtent::completed) {
            reply.code = completion.extent == WorkExtent::not_submitted
                             ? CaptureCode::submission_refused
                             : CaptureCode::cancelled;
            if (working && completion.writer && phase_.dispatch<CaptureMachine::Event::Refused>()) {
                writer_ = std::move(completion.writer);
                reply.active = true;
                return {std::move(reply)};
            }
            return close(std::move(reply));
        }
        if (!completion.failure.ok() || completion.backend_status) {
            reply.code = CaptureCode::file_failure;
            return close(std::move(reply));
        }
        if (opening || active_ == CaptureOperation::append) {
            if (!completion.writer || completion.reference) {
                reply.code = CaptureCode::invariant;
                return close(std::move(reply));
            }
            bool advanced = opening ? phase_.dispatch<CaptureMachine::Event::OpenOk>()
                                    : phase_.dispatch<CaptureMachine::Event::AppendOk>();
            if (!advanced) {
                reply.code = CaptureCode::invariant;
                return close(std::move(reply));
            }
            writer_ = std::move(completion.writer);
            reply.active = true;
            return {std::move(reply)};
        }
        if (completion.writer ||
            (active_ == CaptureOperation::finish) != completion.reference.has_value()) {
            reply.code = CaptureCode::invariant;
            return close(std::move(reply));
        }
        return close(std::move(reply), std::move(completion.reference));
    }
    [[nodiscard]] Joined fail_flow(CaptureNumber number, WorkNumber ticket, FlowFailure failure) {
        CaptureReply reply{CaptureCode::flow_failure, number};
        reply.backend_status = failure.detail;
        reply.flow_failure = failure.kind;
        if (ticket != active_work_ || (phase_.state() != CaptureMachine::State::Opening &&
                                       phase_.state() != CaptureMachine::State::Working))
            return {{CaptureCode::stale, number, ready()}};
        // No file job submitted by the flow allocation/refusal path can outlive
        // this terminal join. Any input writer was destroyed before the receipt.
        return close(std::move(reply));
    }
};

class CapturePool {
    std::uint64_t next_ = 1;
    std::map<CaptureNumber, std::unique_ptr<OwnerCell<CaptureSlot>>> slots_;

  public:
    [[nodiscard]] WorkPlan begin(LedgerNumber ledger, std::string root, CaptureRequest request) {
        if (!next_)
            return {CaptureCode::overflow};
        if (root.empty())
            return {CaptureCode::invalid};
        auto number = CaptureNumber{next_++};
        auto operation =
            OpenRequest{std::move(root), {}, request.pending.call, std::move(request.coverage)};
        slots_.emplace(
            number, std::make_unique<OwnerCell<CaptureSlot>>(ledger, std::move(request.pending)));
        return {CaptureCode::ok, number, WorkNumber{1}, Operation{std::move(operation)}};
    }
    [[nodiscard]] WorkPlan take(CaptureNumber number, CaptureCommand command) {
        auto found = slots_.find(number);
        if (found == slots_.end())
            return {CaptureCode::stale, number};
        return found->second->write(
            [number, command = std::move(command)](CaptureSlot& slot) mutable {
                return slot.take(number, std::move(command));
            });
    }
    [[nodiscard]] Joined settle(CaptureNumber number, WorkNumber ticket,
                                flux_foundry::result_t<Completion, FlowFailure> result) {
        auto found = slots_.find(number);
        if (found == slots_.end())
            return {{CaptureCode::stale, number}};
        auto joined = found->second->write(
            [number, ticket, result = std::move(result)](CaptureSlot& slot) mutable {
                if (!result.has_value())
                    return slot.fail_flow(number, ticket, result.error());
                return slot.settle(number, ticket, std::move(result.value()));
            });
        if (joined.release_lifetime)
            slots_.erase(found);
        return joined;
    }
    [[nodiscard]] bool has_ledger(LedgerNumber ledger) const {
        for (auto const& [_, slot] : slots_)
            if (slot->read([](CaptureSlot const& value) { return value.ledger(); }) == ledger)
                return true;
        return false;
    }
    [[nodiscard]] bool empty() const noexcept {
        return slots_.empty();
    }
};
}
