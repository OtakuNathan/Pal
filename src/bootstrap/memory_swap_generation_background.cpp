#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../include/pal_native/interop/uv/handle.hpp"
#include <utility>
#include "memory_swap_generation_background.hpp"
#include <uv.h>
#define SM_DEF "memory_swap_generation_background_phase.inc"
#include <jacquard/machine.hpp>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native generation background requires explicit outcomes
#endif
namespace pal::native_v1::bootstrap::swap_work {
namespace g = memory::swap_generation;
namespace l3 = memory::l3_inventory;
l3::Outcome generation_admission_outcome(Receipt receipt) {
    if (!receipt.work_error && receipt.generation &&
        receipt.generation->stage == g::Stage::admitted && receipt.status)
        return *transfer::move(receipt).status;
    auto result = receipt.generation ? *std::exchange(receipt.generation, {}) : g::Result{};
    auto row = memory::swap::detail::decode_job(result.job);
    std::string id = row ? std::exchange(row->id, {}) : std::string{};

    return l3::SwapWorkerFault{result.diagnostic.empty()
                                   ? "Native memory migration copy unavailable"
                                   : std::exchange(result.diagnostic, {}),
                               static_cast<int>(result.stage),
                               result.storage.system,
                               result.storage.sqlite,
                               result.storage.cleanup,
                               static_cast<int>(result.storage.extent),
                               result.physical ? static_cast<int>(result.physical->code) : 0,
                               result.creation ? static_cast<int>(result.creation->extent) : 0,
                               receipt.work_error,
                               transfer::move(id)};
}
struct GenerationBackground::Impl {
    struct Phase final : jacquard::MemorySwapGenerationBackgroundPhase::Machine<Phase> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using S = Phase::State;
    using E = Phase::Event;
    Phase phase;
    struct Events {
        Impl* owner;
        void joined(Receipt receipt) const noexcept {
            owner->joined(transfer::move(receipt));
        }
        void launch_notice(std::uint64_t ticket, bool ok) const noexcept {
            owner->notice(ticket, ok);
        }
        void delivered(channel::UserRoute route, bool accepted) const noexcept {
            if (owner->phase.state() != S::DeliveringNotice)
                std::terminate();
            owner->finish_notice(accepted ? NoticeAuthority::external_delivered
                                          : NoticeAuthority::refused,
                                 transfer::move(route));
        }
        void claimed(ControlClaimReceipt value) const noexcept {
            owner->claim_done(transfer::move(value));
        }
        void released(ControlReleaseDisposition value) const noexcept {
            owner->release_done(value);
        }
    } events{this};
    lease::access::shared_access<Events const> callbacks =
        lease::access::make_ro(std::as_const(events));
    Lane lane;
    std::string root, id;
    Claim claim;
    Release release;
    Ready ready;
    Closing closing;
    DeliverNotice deliver_notice;
    Mount mount;
    Final final;
    Idle idle;
    Fatal fatal;
    SleepObserver observe_sleep;
    void sleep_event(bool sleeping) {
        if (observe_sleep)
            observe_sleep(review ? "dreaming:" + review->run : "memory:" + id, sleeping);
    }
    std::optional<AdmissionDone> admission_reply;
    std::optional<Review> review;
    std::optional<ReviewResult> review_result;

    std::optional<Done> pause_reply;
    std::optional<g::Admitted> admitted;
    std::optional<g::Prepared> prepared;
    std::uint64_t notice_sequence = 0;
    NoticeAuthority authority = NoticeAuthority::operator_delivered;
    std::optional<g::Result> completed;
    std::optional<ControlLease> hold;
    std::unique_ptr<uv_timer_t> timer;
    bool stopping = false, mounted = false, released = false, final_work_lost = false,
         pausing = false;
    Impl(uv_loop_s* l, std::string r, Claim c, Release re, Ready rd, Closing cstop, DeliverNotice n,
         Mount m, Final f, Idle i, Fatal ft, SleepObserver observe)
        : lane(l), root(transfer::move(r)), claim(transfer::move(c)), release(transfer::move(re)),
          ready(transfer::move(rd)), closing(transfer::move(cstop)),
          deliver_notice(transfer::move(n)), mount(transfer::move(m)), final(transfer::move(f)),
          idle(transfer::move(i)), fatal(transfer::move(ft)),
          observe_sleep(transfer::move(observe)) {
        timer.reset(storage::try_owner<uv_timer_t>().release());
        if (timer && (!l || uv_timer_init(l, timer.get())))
            timer.reset();
        if (timer)
            timer->data = this;
    }
    template <E event> void move() noexcept {
        if (!phase.dispatch<event>())
            std::terminate();
    }
    bool busy() const noexcept {
        return phase.state() != S::Idle;
    }
    void arm() noexcept {
        if (!timer || uv_is_closing(interop::uv_handle(timer.get())))
            std::terminate();
        if (uv_timer_start(
                timer.get(), [](uv_timer_t* h) { static_cast<Impl*>(h->data)->tick(); }, 10, 0))
            std::terminate();
    }
    void close_timer() noexcept {
        if (!timer)
            return;
        auto* owned = timer.release();
        uv_timer_stop(owned);
        owned->data = owned;
        uv_close(interop::uv_handle(owned), [](uv_handle_t* handle) {
            std::unique_ptr<uv_timer_t> retired(
                static_cast<uv_timer_t*>(uv_handle_get_data(handle)));
        });
    }
    void terminal(bool notify = true) noexcept {
        if (timer)
            uv_timer_stop(timer.get());
        move<E::Done>();
        auto key = std::exchange(id, {});
        auto result = std::exchange(completed, {});
        admitted.reset();
        prepared.reset();
        hold.reset();
        auto bound = std::exchange(mounted, false);
        auto joined = std::exchange(released, false);
        auto lost = std::exchange(final_work_lost, false);
        auto skip = std::exchange(pausing, false) || stopping;
        if (review) {
            auto done = std::exchange(review->done, {});
            review.reset();
            if (result)
                review_result->outcome.emplace<g::Result>(*transfer::move(result));
            review_result->mounted = bound && !lost;
            review_result->released = joined;
            done(*std::exchange(review_result, {}));
        } else if (notify && final)
            final(transfer::move(key), transfer::move(result), bound && !lost, joined && !lost,
                  skip);
        if (stopping)
            close_timer();
        if (idle)
            idle();
    }
    void dispatch(Command command) noexcept {
        auto accepted = submit(lane.port(), transfer::move(command),
                               [port = callbacks](Receipt r) { port->joined(transfer::move(r)); });
        if (accepted != Enqueue::queued)
            joined({{}, {}, UV_ENOMEM});
    }
    void pause_work() noexcept {
        admitted.reset();
        prepared.reset();
        move<E::Pause>();
        dispatch(Pause{root, id});
    }
    void abort(g::Prepared work, std::string diagnostic) noexcept {
        admitted.reset();
        prepared.reset();
        move<E::Abort>();
        dispatch(AbortGeneration{transfer::move(work), transfer::move(diagnostic)});
    }
    void notice(std::uint64_t sequence, bool delivered) noexcept {
        if (phase.state() != S::Notice || notice_sequence != sequence)
            return;
        if (stopping || !delivered) {
            auto work = std::exchange(admitted->work, {});
            return abort(transfer::move(work),
                         stopping ? "Migration interrupted; resume this job"
                                  : "Native migration launch notice was not delivered");
        }
        auto work = *std::exchange(admitted, {});
        admitted.reset();
        move<E::Notified>();
        dispatch(CopyGeneration{transfer::move(work)});
    }
    Enqueue reviewed(std::uint64_t ticket, ReviewReply reply) noexcept {
        if (!review || phase.state() != S::Reviewing || ticket != notice_sequence)
            return Enqueue::invalid;
        if (auto* candidate = std::get_if<Candidate>(&reply)) {
            if (stopping || closing())
                review_result->outcome.emplace<ReviewFailure>(
                    ReviewFailure{"Review interrupted before publication"});
            else if (candidate->evidence.run != review->run || candidate->generation.empty() ||
                     candidate->generation == review->source)
                review_result->outcome.emplace<ReviewFailure>(
                    ReviewFailure{"Reviewed generation identity mismatch"});
            else {
                move<E::Reviewed>();
                dispatch(g::Reviewed{root, review->source, std::exchange(candidate->generation, {}),
                                     std::exchange(candidate->evidence, {}),
                                     std::exchange(review->facet, {})});
                return Enqueue::queued;
            }
        } else if (auto* failure = std::get_if<ReviewFailure>(&reply))
            review_result->outcome.emplace<ReviewFailure>(std::exchange(*failure, {}));
        else
            review_result->outcome.emplace<Unchanged>();
        move<E::Join>();
        release_hold();
        return Enqueue::queued;
    }
    void claim_done(ControlClaimReceipt receipt) noexcept {
        if (phase.state() != S::Claiming)
            std::terminate();
        if (auto* value = std::get_if<ControlClaimed>(&receipt)) {
            hold.emplace(value->owner);
            sleep_event(true);
            if (review)
                review_result->claimed = true;
            if (closing())
                stopping = true;
            if (stopping || pause_reply) {
                move<E::Join>();
                return release_hold();
            }
            if (review) {
                move<E::Review>();
                auto start = std::exchange(review->start, {});
                const auto ticket = notice_sequence;
                const auto result = start(ticket);
                if (result != Enqueue::queued)
                    reviewed(ticket,
                             ReviewFailure{"Review submission refused", static_cast<int>(result)});
                return;
            }
            move<E::Claimed>();
            return dispatch(InspectNoticeRoute{root});
        }
        move<E::Retry>();
        if (pause_reply)
            return pause_work();
        if (stopping || std::get<ControlRefused>(receipt).reason == ControlUnavailable::closing) {
            if (review)
                return terminal();
            auto work = *std::exchange(prepared, {});
            return abort(transfer::move(work), "Migration interrupted; resume this job");
        }
        arm();
    }
    void finish_notice(NoticeAuthority proof,
                       std::optional<channel::UserRoute> route = {}) noexcept {
        // Resident shutdown waits on this exclusive hold, so the eventual
        // service shutdown callback is too late to fence final work.
        if (closing())
            stopping = true;
        if (stopping || pause_reply) {
            move<E::Join>();
            return release_hold();
        }
        move<E::NoticeJoined>();
        auto work = *std::exchange(prepared, {});
        prepared.reset();
        dispatch(FinishGeneration{transfer::move(work), proof, transfer::move(route)});
    }
    void inspect_notice(Receipt receipt) noexcept {
        if (closing())
            stopping = true;
        if (stopping || pause_reply)
            return finish_notice(NoticeAuthority::refused);
        if (receipt.work_error || !receipt.notice_route || !receipt.notice_route->failure.ok())
            return finish_notice(authority == NoticeAuthority::no_route
                                     ? NoticeAuthority::cold_refused
                                     : NoticeAuthority::refused);
        auto route = std::exchange(receipt.notice_route->value, {});
        if (!route)
            return finish_notice(authority);
        if (authority == NoticeAuthority::no_route)
            return finish_notice(NoticeAuthority::cold_refused);
        if (route->channel == "socket")
            return finish_notice(authority);
        move<E::DeliverNotice>();
        auto exact = *route;
        auto accepted =
            deliver_notice(*transfer::move(route),
                           [port = callbacks, exact = transfer::move(exact)](bool ok) mutable {
                               port->delivered(std::exchange(exact, {}), ok);
                           });
        if (!accepted)
            finish_notice(NoticeAuthority::refused);
    }
    void release_done(ControlReleaseDisposition disposition) noexcept {
        if (phase.state() != S::Releasing)
            std::terminate();
        released = disposition == ControlReleaseDisposition::released;
        if (released)
            sleep_event(false);
        hold.reset();
        if (pause_reply && released)
            return pause_work();
        if (prepared && released) {
            auto work = *std::exchange(prepared, {});
            return abort(transfer::move(work), "Migration interrupted; resume this job");
        }
        if (pause_reply) {
            auto done = std::exchange(pause_reply, {}).value_or(Done{});
            done({{}, {}, UV_EIO});
        }
        terminal();
    }
    void release_hold() noexcept {
        if (!hold)
            std::terminate();
        auto accepted =
            release(*hold, ReceiptSink<ControlReleaseDisposition>(
                               [port = callbacks](ControlReleaseDisposition disposition) noexcept {
                                   port->released(disposition);
                               }));
        if (accepted == Enqueue::full)
            arm();
        else if (accepted != Enqueue::queued) {
            if (fatal)
                fatal();
            hold.reset();
            if (pause_reply) {
                auto done = std::exchange(pause_reply, {}).value_or(Done{});
                done({{}, {}, UV_EIO});
            }
            terminal();
        }
    }
    void tick() noexcept {
        if (phase.state() == S::Releasing)
            return release_hold();
        if (phase.state() != S::Waiting)
            return;
        if (review && (stopping || closing()))
            return terminal();
        if (stopping) {
            if (pause_reply)
                return pause_work();
            auto work = *std::exchange(prepared, {});
            return abort(transfer::move(work), "Migration interrupted; resume this job");
        }
        if (pause_reply)
            return pause_work();
        if (!ready())
            return arm();
        move<E::Claim>();
        auto accepted = claim(ReceiptSink<ControlClaimReceipt>(
            [port = callbacks](ControlClaimReceipt value) noexcept {
                port->claimed(transfer::move(value));
            }));
        if (accepted != Enqueue::queued) {
            move<E::Retry>();
            if (review && accepted != Enqueue::full) {
                review_result->outcome.emplace<ReviewFailure>(
                    ReviewFailure{"Maintenance admission refused", static_cast<int>(accepted)});
                return terminal();
            }
            arm();
        }
    }
    void joined(Receipt receipt) noexcept {
        switch (phase.state()) {
        case S::Admitting: {
            auto done = std::exchange(admission_reply, {}).value_or(AdmissionDone{});
            if (receipt.work_error || !receipt.generation || !receipt.generation->admitted ||
                receipt.generation->stage != g::Stage::admitted) {
                if (done)
                    done(transfer::move(receipt), {});
                return terminal(false);
            }
            admitted.emplace(*std::exchange(receipt.generation->admitted, {}));
            id.assign(admitted->work.id);
            if (stopping) {
                if (done)
                    done(transfer::move(receipt), {});
                auto work = std::exchange(admitted->work, {});
                return abort(transfer::move(work), "Migration interrupted; resume this job");
            }
            move<E::Admitted>();
            if (authority == NoticeAuthority::no_route) {
                const bool proved = receipt.notice == NoticeAuthority::no_route;
                if (done)
                    done(transfer::move(receipt), {});
                return notice(notice_sequence, proved);
            }
            if (done)
                done(transfer::move(receipt), [port = callbacks, sequence = notice_sequence](
                                                  bool ok) { port->launch_notice(sequence, ok); });
            else
                notice(notice_sequence, false);
            return;
        }
        case S::Copying: {
            if (receipt.generation && receipt.generation->stage == g::Stage::prepared &&
                receipt.generation->next && !receipt.work_error) {
                prepared.emplace(*std::exchange(receipt.generation->next, {}));
                if (pause_reply)
                    return pause_work();
                if (stopping) {
                    auto work = *std::exchange(prepared, {});
                    return abort(transfer::move(work), "Migration interrupted; resume this job");
                }
                move<E::Copied>();
                arm();
                return;
            }
            if (receipt.generation)
                completed.emplace(*std::exchange(receipt.generation, {}));
            else
                completed.reset();
            if (!completed) {
                completed.emplace();
                completed->stage = g::Stage::snapshot;
                completed->diagnostic.assign("Native migration copy work receipt unavailable");
            }
            if (pause_reply)
                return pause_work();
            return terminal();
        }
        case S::Aborting:
            if (receipt.generation)
                completed.emplace(*std::exchange(receipt.generation, {}));
            else
                completed.reset();
            if (!completed) {
                completed.emplace();
                completed->stage = g::Stage::aborted;
                completed->diagnostic.assign("Native migration interruption receipt unavailable");
            }
            return terminal();
        case S::InspectingNotice:
            return inspect_notice(transfer::move(receipt));
        case S::Finalizing: {
            if (review)
                review_result->work_error = receipt.work_error;
            if (receipt.generation)
                completed.emplace(*std::exchange(receipt.generation, {}));
            if (receipt.work_error || !completed) {
                final_work_lost = true;
                if (!completed) {
                    completed.emplace();
                    completed->stage = g::Stage::publication;
                    completed->diagnostic.assign("Native final work receipt unavailable");
                }
            }
            if (completed && completed->stage == g::Stage::published)
                mounted = mount(lease::access::make_ro(std::as_const(*completed)));
            bool uncertain_fence = false;
            if (completed && completed->fence &&
                completed->fence->stage != memory::active_fence::Stage::complete) {
                auto const* f = &*completed->fence;
                using Extent = memory::active_fence::Extent;
                uncertain_fence =
                    f->held || f->catalogue != Extent::not_applied ||
                    (f->guard != Extent::not_applied && f->restored != Extent::committed);
            }
            if (final_work_lost || uncertain_fence ||
                (completed &&
                 ((completed->publication &&
                   completed->publication->settlement.extent != memory::swap::Extent::not_applied &&
                   !mounted) ||
                  (completed->release &&
                   completed->release->stage != memory::active_fence::Stage::complete)))) {
                if (fatal)
                    fatal();
            }
            move<E::Join>();
            return release_hold();
        }
        case S::Pausing: {
            auto done = std::exchange(pause_reply, {}).value_or(Done{});
            // A joined final publication may still need its mount failure
            // diagnosed; pausing never masks that receipt.
            terminal();
            if (done)
                done(transfer::move(receipt));
            return;
        }
        default:
            std::terminate();
        }
    }
};
GenerationBackground::GenerationBackground(uv_loop_s* l, std::string root, Claim c, Release r,
                                           Ready rd, Closing cstop, DeliverNotice n, Mount m,
                                           Final f, Idle i, Fatal ft, SleepObserver observe)
    : impl_(storage::try_owner<Impl>(l, transfer::move(root), transfer::move(c), transfer::move(r),
                                     transfer::move(rd), transfer::move(cstop), transfer::move(n),
                                     transfer::move(m), transfer::move(f), transfer::move(i),
                                     transfer::move(ft), transfer::move(observe))) {}
GenerationBackground::~GenerationBackground() {
    if (impl_ && (impl_->busy() || impl_->timer))
        std::terminate();
}
bool GenerationBackground::valid() const noexcept {
    return impl_ && impl_->timer && impl_->claim && impl_->release && impl_->ready &&
           impl_->closing && impl_->deliver_notice && impl_->mount;
}
bool GenerationBackground::busy() const noexcept {
    return impl_ && impl_->busy();
}
bool GenerationBackground::running(std::string_view id) const noexcept {
    return impl_ && impl_->busy() && impl_->id == id;
}
Enqueue GenerationBackground::start(Command command, std::string id, AdmissionDone done) noexcept {
    if (!valid() || impl_->stopping)
        return Enqueue::closed;
    if (impl_->busy())
        return Enqueue::full;
    if (!done || impl_->notice_sequence == std::numeric_limits<std::uint64_t>::max())
        return Enqueue::invalid;
    if (!std::holds_alternative<AdmitGeneration>(command) &&
        !std::holds_alternative<AdmitNewGeneration>(command))
        return Enqueue::invalid;
    impl_->authority = NoticeAuthority::operator_delivered;
    if (auto* request = std::get_if<AdmitGeneration>(&command);
        request && request->request.recovery)
        impl_->authority = NoticeAuthority::no_route;
    ++impl_->notice_sequence;
    impl_->id.assign(transfer::move(id));
    impl_->admission_reply.emplace(transfer::move(done));
    impl_->move<Impl::E::Begin>();
    impl_->dispatch(transfer::move(command));
    return Enqueue::queued;
}
Enqueue GenerationBackground::schedule_review(Review request) noexcept {
    if (!valid() || impl_->stopping || impl_->closing())
        return Enqueue::closed;
    if (impl_->busy())
        return Enqueue::full;
    if (request.run.empty() || request.source.empty() || !request.facet || !request.start ||
        !request.done || impl_->notice_sequence == std::numeric_limits<std::uint64_t>::max())
        return Enqueue::invalid;
    ++impl_->notice_sequence;
    impl_->review.emplace(transfer::move(request));
    impl_->review_result.emplace(
        ReviewResult{ReviewFailure{"Review interrupted before admission"}});
    impl_->move<Impl::E::ScheduleReview>();
    impl_->arm();
    return Enqueue::queued;
}
Enqueue GenerationBackground::reviewed(std::uint64_t ticket, ReviewReply reply) noexcept {
    if (!impl_)
        return Enqueue::closed;
    return impl_->reviewed(ticket, transfer::move(reply));
}
Enqueue GenerationBackground::pause(std::string id, Done done) noexcept {
    if (!impl_ || impl_->review || impl_->stopping || !impl_->busy() || id != impl_->id ||
        impl_->pause_reply || !done)
        return Enqueue::full;
    auto phase = impl_->phase.state();
    if (phase == Impl::S::Admitting || phase == Impl::S::Aborting || phase == Impl::S::Pausing)
        return Enqueue::full;
    impl_->pause_reply.emplace(transfer::move(done));
    impl_->pausing = true;
    if (phase == Impl::S::Notice || phase == Impl::S::Waiting)
        impl_->pause_work();
    return Enqueue::queued;
}
void GenerationBackground::stop() noexcept {
    if (!impl_)
        return;
    impl_->stopping = true;
    auto phase = impl_->phase.state();
    if (phase == Impl::S::Idle)
        impl_->close_timer();
    else if (phase == Impl::S::Notice) {
        auto work = std::exchange(impl_->admitted->work, {});
        impl_->abort(transfer::move(work), "Migration interrupted; resume this job");
    } else if (phase == Impl::S::Waiting) {
        if (impl_->review)
            return impl_->terminal();
        auto work = *std::exchange(impl_->prepared, {});
        impl_->abort(transfer::move(work), "Migration interrupted; resume this job");
    }
}
}
