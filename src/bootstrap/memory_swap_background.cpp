#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include "memory_swap_background.hpp"
#include <uv.h>
#define SM_DEF "memory_swap_background_phase.inc"
#include <jacquard/machine.hpp>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory swap background requires explicit outcomes
#endif
namespace pal::native_v1::bootstrap::swap_work {
namespace {
namespace r = memory::swap_runner;
namespace l3 = memory::l3_inventory;
bool successful(Receipt const* receipt) noexcept {
    return !receipt->work_error &&
           (receipt->result.code == r::Code::batch || receipt->result.code == r::Code::terminal) &&
           receipt->result.physical != memory::index_refresh::Code::unconfirmed;
}
}
l3::SwapWorkerFault Receipt::failure(std::string fallback) const {
    auto const* storage = &result.storage;
    return {result.diagnostic.empty() ? transfer::move(fallback) : result.diagnostic,
            static_cast<int>(storage->stage),
            storage->system,
            storage->sqlite,
            storage->cleanup,
            static_cast<int>(storage->extent),
            static_cast<int>(result.physical),
            static_cast<int>(result.launch),
            work_error,
            {}};
}
l3::Outcome launch_outcome(Receipt receipt) {
    if (receipt.status && std::holds_alternative<l3::Fault>(*receipt.status) &&
        receipt.result.diagnostic.empty() && !receipt.work_error &&
        receipt.result.storage.extent == memory::swap::Extent::not_applied &&
        receipt.result.launch == memory::swap::Extent::not_applied)
        return *transfer::move(receipt).status;
    if (successful(&receipt) && receipt.status &&
        std::holds_alternative<l3::SwapStatusSnapshot>(*receipt.status))
        return *transfer::move(receipt).status;
    return receipt.failure("Native memory swap resume outcome unavailable");
}
l3::Outcome pause_outcome(Receipt receipt) {
    if (!receipt.work_error && receipt.status)
        return *transfer::move(receipt).status;
    return receipt.failure("Native memory swap pause work receipt unavailable");
}
struct Background::Impl {
    struct Phase final : jacquard::MemorySwapBackgroundPhase::Machine<Phase> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using S = Phase::State;
    using E = Phase::Event;
    Phase phase;
    struct Events {
        Impl* owner;
        void joined(Receipt r) const noexcept {
            owner->joined(transfer::move(r));
        }
    } events{this};
    lease::access::shared_access<Events const> callbacks =
        lease::access::make_ro(std::as_const(events));
    Lane lane;
    std::string root, id;
    Idle idle;
    Diagnostic diagnose;
    std::optional<Done> reply;
    bool stopping = false;
    Impl(uv_loop_s* source, std::string path, Idle done, Diagnostic diagnostic)
        : lane(source), root(transfer::move(path)), idle(transfer::move(done)),
          diagnose(transfer::move(diagnostic)) {}
    template <E event> void move() noexcept {
        if (!phase.dispatch<event>())
            std::terminate();
    }
    bool busy() const noexcept {
        return phase.state() != S::Idle;
    }
    void complete_idle() noexcept {
        if (idle)
            idle();
    }
    void terminal(Receipt receipt, bool answer, bool log) noexcept {
        move<E::Terminal>();
        id.clear();
        auto done = std::exchange(reply, {}).value_or(Done{});
        if (log && !successful(&receipt) && diagnose)
            diagnose(receipt.failure("Native background memory index work refused"));
        if (answer && done)
            done(transfer::move(receipt));
        complete_idle();
    }
    void dispatch(Command command) noexcept {
        auto admitted =
            submit(lane.port(), transfer::move(command),
                   [port = callbacks](Receipt receipt) { port->joined(transfer::move(receipt)); });
        if (admitted != Enqueue::queued)
            joined({{}, {}, UV_ENOMEM});
    }
    void advance(r::Batch batch) noexcept {
        switch (phase.state()) {
        case S::Running:
            dispatch(Next{transfer::move(batch)});
            return;
        case S::PausePending:
            move<E::Joined>();
            // The batch receipt was joined. Its operation cannot be in flight.
            batch.facet.reset();
            dispatch(Pause{root, id});
            return;
        case S::StopPending:
            move<E::Continue>();
            [[fallthrough]];
        case S::StopWork:
            dispatch(Interrupt{transfer::move(batch)});
            return;
        default:
            std::terminate();
        }
    }
    void joined(Receipt receipt) noexcept {
        auto next = std::exchange(receipt.result.next, {});
        if (receipt.work_error || receipt.result.code != r::Code::batch)
            next.reset();
        switch (phase.state()) {
        case S::Launching:
        case S::StopLaunching: {
            if (!next)
                return terminal(transfer::move(receipt), true, false);
            move<E::Continue>();
            // The launch reply observes the durable indexing admission and the
            // exact active slot, before any next provider batch is submitted.
            auto done = std::exchange(reply, {}).value_or(Done{});
            if (done)
                done(transfer::move(receipt));
            return advance(*transfer::move(next));
        }
        case S::Running:
            if (!next)
                return terminal(transfer::move(receipt), false, true);
            move<E::Continue>();
            return advance(*transfer::move(next));
        case S::PausePending:
            if (!successful(&receipt) && diagnose)
                diagnose(receipt.failure("Native batch receipt refused before pause"));
            next.reset();
            move<E::Joined>();
            dispatch(Pause{root, id});
            return;
        case S::StopPending:
            if (!next)
                return terminal(transfer::move(receipt), false, true);
            return advance(*transfer::move(next));
        case S::PauseWork:
            return terminal(transfer::move(receipt), true, false);
        case S::StopWork:
            // The interruption is an intentional failure record, not an
            // unsolicited provider failure, but an unconfirmed receipt remains visible.
            {
                const bool unconfirmed =
                    receipt.work_error ||
                    receipt.result.storage.stage != memory::swap::Stage::complete ||
                    receipt.result.code == r::Code::unconfirmed;
                return terminal(transfer::move(receipt), false, unconfirmed);
            }
        default:
            std::terminate();
        }
    }
};
Background::Background(uv_loop_s* loop, std::string root, Idle idle, Diagnostic diagnostic)
    : impl_(storage::try_owner<Impl>(loop, transfer::move(root), transfer::move(idle),
                                     transfer::move(diagnostic))) {}
Background::~Background() {
    if (impl_ && impl_->busy())
        std::terminate();
}
bool Background::busy() const noexcept {
    return impl_ && impl_->busy();
}
bool Background::running(std::string_view id) const noexcept {
    return impl_ && impl_->busy() && impl_->id == id;
}
Enqueue Background::start(std::string id, std::unique_ptr<memory::index_refresh::Operation> facet,
                          Done done,
                          std::optional<memory::swap::RecoverySelection> recovery) noexcept {
    if (!impl_ || impl_->stopping)
        return Enqueue::closed;
    if (impl_->busy())
        return Enqueue::full;
    if (id.empty() || !done || (recovery && recovery->id != id))
        return Enqueue::invalid;
    impl_->id.assign(transfer::move(id));
    impl_->reply.emplace(transfer::move(done));
    impl_->move<Impl::E::Begin>();
    impl_->dispatch(Start{impl_->root, impl_->id, transfer::move(facet), transfer::move(recovery)});
    return Enqueue::queued;
}
Enqueue Background::pause(std::string id, Done done) noexcept {
    if (!impl_ || impl_->stopping)
        return Enqueue::closed;
    if (impl_->phase.state() != Impl::S::Running || impl_->id != id || impl_->reply)
        return Enqueue::full;
    if (!done)
        return Enqueue::invalid;
    impl_->reply.emplace(transfer::move(done));
    impl_->move<Impl::E::Pause>();
    return Enqueue::queued;
}
void Background::stop() noexcept {
    if (!impl_)
        return;
    impl_->stopping = true;
    if (impl_->phase.state() == Impl::S::Launching || impl_->phase.state() == Impl::S::Running)
        impl_->move<Impl::E::Stop>();
}
}
