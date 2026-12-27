#pragma once
#include "worker_authority.hpp"
#include "logical_pool_owner.hpp"
#include "file_execution_bindings.hpp"
#include <utility/close_gate.h>
#include "file_registry.hpp"
#include "file_registry_scope.hpp"
#include "file_commit_awaitable.hpp"
#include "file_io_awaitable.hpp"
#include "file_read_service.hpp"
#include "file_text_awaitable.hpp"
#include "file_mutation_service.hpp"
#include "file_helper_intents.hpp"
#include "snapshot_capture_pool.hpp"
#include "pal_native/static_flow.hpp"
#include <uv.h>
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <variant>
#include <semaphore>
#include "../detail/blocking_replies.hpp"
#include <sys/socket.h>
#include <unistd.h>

namespace pal::native_v1::execution {
// The compatibility caller owns the other socket endpoint. The FF owner
// never touches a Python object/GIL and never waits while delivering a grant.
class SocketNotice final : public GrantNotice {
    int fd_;

  public:
    explicit SocketNotice(int fd) noexcept : fd_(fd) {}
    ~SocketNotice() override {
        if (fd_ >= 0)
            ::close(fd_);
    }
    [[nodiscard]] bool deliver(GateCode code) noexcept override {
        unsigned char byte = static_cast<unsigned char>(code);
        int flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        ssize_t sent;
        do {
            sent = ::send(fd_, &byte, 1, flags);
        } while (sent < 0 && errno == EINTR);
        return sent == 1;
    }
};

class GateLane final {
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    static constexpr std::size_t max_capacity = 8192;
    const std::size_t capacity_, worker_capacity_;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    bool started_ = false, joined_ = false;
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    // Stable lifetime through the joined FF lane. Only the owner thread
    // uses this bare authority after launch; producers submit owning values.
    RegistryAuthority registry_;
    lease::access::exclusive_access<RegistryAuthority> registry_access_{
        lease::access::make_rw(registry_)};
    GateAuthority authority_;
    WorkerAuthority workers_;
    logical::PoolOwner logical_;
    template <class> friend struct file_execution::Bindings;
    std::optional<OwnerCell<file_registry::Registry>> file_registry_;
    std::optional<file_scope::Boundary> file_scope_;
    std::optional<OwnerCell<file_mutation::Intents>> file_helpers_;
    std::optional<file_execution::Service> file_execution_;
    flux_foundry::detail::close_gate file_calls_, file_replies_;
    std::atomic<bool> file_stopping_{false}, file_join_scheduled_{false};
    snapshots::Pool snapshots_;
    snapshots::files::CapturePool captures_;
    GateCode init_ = GateCode::unavailable, exit_ = GateCode::ok;
    // Transport-only capacity credits and close bit in one CAS domain.
    // A quiescent close cannot transiently reject a live lease's release.
    static constexpr std::uint64_t stop = std::uint64_t{1} << 63;
    static constexpr unsigned requests_shift = 0, completions_shift = 16, inspection_shift = 32,
                              registry_shift = 37, workers_shift = 42, logical_shift = 58;
    static constexpr std::uint64_t field_mask(unsigned shift) noexcept {
        return shift == inspection_shift || shift == registry_shift || shift == logical_shift
                   ? 0x1f
                   : 0xffff;
    }
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::atomic<std::uint64_t> admission_{0}, next_{1};
    [[nodiscard]] bool closing() const noexcept {
        return admission_.load(std::memory_order_acquire) & stop;
    }
    [[nodiscard]] bool reserve(unsigned shift, std::size_t bound) noexcept {
        auto current = admission_.load(std::memory_order_acquire);
        while (!(current & stop) && ((current >> shift) & field_mask(shift)) < bound) {
            if (admission_.compare_exchange_weak(current, current + (std::uint64_t{1} << shift),
                                                 std::memory_order_acq_rel,
                                                 std::memory_order_acquire))
                return true;
        }
        return false;
    }
    void return_credit(unsigned shift, std::size_t count = 1) noexcept {
        admission_.fetch_sub(static_cast<std::uint64_t>(count) << shift, std::memory_order_release);
    }
    [[nodiscard]] GateTicketNumber next_ticket() noexcept {
        auto current = next_.load(std::memory_order_relaxed);
        while (current) {
            if (next_.compare_exchange_weak(current, current + 1, std::memory_order_relaxed))
                return {current};
        }
        return {};
    }
    static void thread_entry(void* opaque) noexcept {
        static_cast<GateLane*>(opaque)->run();
    }
    void run() noexcept {
        if (uv_loop_init(&loop_) != 0) {
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, capacity_ * 2 + worker_capacity_ * 2 + 256, 32);
        if (executor_->error() != 0) {
            executor_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        try {
#endif
            file_helpers_.emplace();
            file_registry_.emplace();
            file_scope_.emplace(32);
            file_execution_.emplace(file_execution::Bindings<GateLane>::make(
                {this,
                 [](void* route, file_execution::Ticket ticket) noexcept {
                     auto* lane = static_cast<GateLane*>(route);
                     lane->file_execution_->progress(ticket);
                     lane->file_execution_->pump();
                 },
                 [](void* route) noexcept {
                     auto* lane = static_cast<GateLane*>(route);
                     lane->file_calls_.release();
                     lane->return_credit(requests_shift);
                     lane->maybe_close_file_executor();
                 }},
                &loop_, &*executor_,
                [](void* route) noexcept {
                    auto* lane = static_cast<GateLane*>(route);
                    return lane->closing() ? logical::Code::closed : lane->file_scope_->health();
                },
                [](void* route) noexcept {
                    auto* lane = static_cast<GateLane*>(route);
                    if (!lane->reserve(requests_shift,
                                       lane->capacity_ + file_execution::work_capacity + 1))
                        return false;
                    if (lane->file_calls_.try_acquire())
                        return true;
                    lane->return_credit(requests_shift);
                    return false;
                },
                [](void* route) noexcept {
                    return static_cast<GateLane*>(route)->file_replies_.try_acquire();
                },
                [](void* route) noexcept {
                    auto* lane = static_cast<GateLane*>(route);
                    lane->file_replies_.release();
                    lane->maybe_close_file_executor();
                }));
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        } catch (std::bad_alloc const&) {
        }
#endif
        if (!file_scope_ || !*file_scope_ || !file_execution_) {
            file_execution_.reset();
            file_scope_.reset();
            file_registry_.reset();
            file_helpers_.reset();
            executor_->close();
            uv_run(&loop_, UV_RUN_DEFAULT);
            executor_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        init_ = GateCode::ok;
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        exit_ = authority_.shutdown();
        authority_.publish_refusals();
        if (exit_ != GateCode::ok)
            std::fprintf(stderr,
                         "native execution gate stopped with unbalanced leases (status %d)\n",
                         static_cast<int>(exit_));
        if (workers_.size()) {
            exit_ = GateCode::busy;
            std::fputs("native execution owner stopped with unjoined workers\n", stderr);
        }
        if (!captures_.empty()) {
            exit_ = GateCode::busy;
            std::fputs("native snapshot owner stopped with unjoined captures\n", stderr);
        }
        if (snapshots_.close_all() != snapshots::Code::ok) {
            exit_ = GateCode::busy;
            std::fputs("native snapshot owner teardown failed\n", stderr);
        }
        // Keep the closed transport inventory alive until the facade is destroyed:
        // late Portal calls inspect its closed gates after the owner loop has joined.
        const auto files_closed = logical_.write([this](logical::StorePool& pool) {
            return file_registry_->write(
                [&](file_registry::Registry& value) { return value.close(pool); });
        });
        if (files_closed.code != logical::Code::ok ||
            files_closed.value != file_registry::Error::none) {
            exit_ = GateCode::busy;
            std::fputs("native file registry stopped with unjoined file operation\n", stderr);
        }
        file_registry_.reset();
        file_helpers_.reset();
        file_scope_.reset();
        if (logical_.close_all() != logical::Code::ok) {
            exit_ = GateCode::wrong_phase;
            std::fputs("native logical owner teardown failed\n", stderr);
        }
        if (uv_loop_close(&loop_) != 0) {
            exit_ = GateCode::io_error;
            std::fputs("native execution gate loop close failed\n", stderr);
        }
    }
    // The number of synchronous ABI callers is a separate bounded
    // transport reservation, not the number of logical execution gates.
    static constexpr std::size_t boundary_capacity(std::size_t capacity,
                                                   std::size_t workers) noexcept {
        return capacity && capacity <= max_capacity && workers <= capacity
                   ? std::min<std::size_t>(256, capacity + workers * 2 + 48)
                   : 0;
    }
    using ReplyPool = ::pal::native_v1::detail::BlockingReplies<256, 1024>;
    using ReplyTicket = ReplyPool::Ticket;
    ReplyPool replies_;
    struct ContextSlot {
        std::uint64_t incarnation;
        ::pal::native_v1::detail::ReplyValue<256> value;
        template <class Context>
        ContextSlot(std::uint64_t id, Context context) noexcept
            : incarnation(id), value(std::move(context)) {}
    };
    using ContextSlots = std::vector<std::optional<ContextSlot>>;
    OwnerCell<ContextSlots> contexts_;

    template <class R, class Context = std::monostate> struct BoundaryReceipt {
        GateLane* owner;
        ReplyTicket ticket;
        void set_context(Context context) const noexcept {
            owner->contexts_.write(
                [ticket = ticket, context = std::move(context)](auto& slots) mutable {
                    if (slots[ticket.slot])
                        std::terminate();
                    slots[ticket.slot].emplace(ticket.incarnation, std::move(context));
                });
        }
        Context take_context() const noexcept {
            return owner->contexts_.write([ticket = ticket](auto& slots) {
                auto& slot = slots[ticket.slot];
                if (!slot || slot->incarnation != ticket.incarnation)
                    std::terminate();
                auto result = std::move(slot->value).template take<Context>();
                slot.reset();
                return result;
            });
        }
        void deliver(R value) const noexcept {
            // File context must have returned to the owner before publication.
            if (owner->contexts_.read(
                    [ticket = ticket](auto const& slots) { return bool(slots[ticket.slot]); }))
                std::terminate();
            owner->replies_.complete(ticket, std::move(value));
        }
    };
    template <class R, class Context = std::monostate, class Start, class Refuse>
    [[nodiscard]] R boundary_command(Start start, Refuse refuse, unsigned shift) noexcept {
        if (init_ != GateCode::ok || closing())
            return refuse(true);
        auto bound = shift == completions_shift ? capacity_ + worker_capacity_ * 2 : 16;
        if (!reserve(shift, bound))
            return refuse(closing());
        auto ticket = replies_.try_reserve();
        if (!ticket) {
            return_credit(shift);
            return refuse(closing());
        }
        Task task{[this, ticket = *ticket, start = std::move(start)]() mutable noexcept {
            start(BoundaryReceipt<R, Context>{this, ticket});
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return_credit(shift);
            return refuse(closing());
        }
        auto result = replies_.template take<R>(*ticket);
        return_credit(shift);
        return result;
    }
    template <class R, class F>
    [[nodiscard]] R command(F fn, R closed, R busy, unsigned shift) noexcept {
        return boundary_command<R>(
            [this, fn = std::move(fn)](auto receipt) mutable noexcept {
                auto result = fn(authority_);
                receipt.deliver(std::move(result));
                file_execution_->pump();
            },
            [closed = std::move(closed), busy = std::move(busy)](bool stopped) mutable -> R {
                return stopped ? std::move(closed) : std::move(busy);
            },
            shift);
    }
    using CaptureReply = snapshots::files::CaptureReply;
    using CaptureCode = snapshots::files::CaptureCode;
    using CaptureNumber = snapshots::files::CaptureNumber;
    using FileResult =
        flux_foundry::result_t<snapshots::files::Completion, snapshots::files::FlowFailure>;
    struct CaptureWork {
        CaptureNumber number{};
        snapshots::files::WorkNumber ticket{};
    };
    struct CaptureCompletion {
        CaptureReply reply;
        bool release_lifetime = false;
    };
    // FileAwaitable resumes on this owner loop, including inline submission
    // refusal. Settle the exact ticket before publishing the terminal DTO.
    // No physical result or intermediate receipt returns to the producer.
    template <class R, class Work, auto Settle> struct FileReceiver {
        using value_type = FileResult;
        GateLane* owner;
        BoundaryReceipt<R, Work> receipt;
        void emplace(FileResult&& result) noexcept {
            auto work = receipt.take_context();
            receipt.deliver((owner->*Settle)(std::move(work), std::move(result)));
        }
    };
    using CaptureReceipt = BoundaryReceipt<CaptureCompletion, CaptureWork>;
    void start_capture_work(snapshots::files::WorkPlan plan, CaptureReceipt receipt,
                            bool begin) noexcept {
        using namespace snapshots::files;
        if (plan.code != CaptureCode::ok || !plan.operation) {
            auto code = plan.code == CaptureCode::ok ? CaptureCode::invariant : plan.code;
            receipt.deliver(
                {{code, plan.number,
                  plan.number.value && code != CaptureCode::stale && code != CaptureCode::closed},
                 begin});
            return;
        }
        receipt.set_context(CaptureWork{plan.number, plan.ticket});
        start_file_operation(
            std::move(*plan.operation),
            FileReceiver<CaptureCompletion, CaptureWork, &GateLane::settle_capture_work>{
                this, std::move(receipt)});
    }
    template <class Receiver>
    void start_file_operation(snapshots::files::Operation operation, Receiver receiver) noexcept {
        using namespace snapshots::files;
        // The immutable blueprint has resident image lifetime; every physical
        // FF receipt joins before that owner can be torn down. Borrow its view
        // without allocating or reference-counting a blueprint control block.
        static const auto blueprint = flux_foundry::make_blueprint<Job, FlowFailure>() |
                                      ff_static::await_inline<FileAwaitable>() |
                                      flux_foundry::end();
        auto runner = flux_foundry::make_runner_view(blueprint, receiver);
        // This static blueprint is always present. FF declines to start only if
        // controller allocation fails, before any file effect or receiver call.
        if (!runner(Job{&loop_, std::move(operation)}))
            receiver.emplace(
                flux_foundry::error_t<FlowFailure>{FlowFailure{FlowFailure::Kind::allocation}});
    }
    [[nodiscard]] CaptureCompletion settle_capture_work(CaptureWork work,
                                                        FileResult physical) noexcept {
        using namespace snapshots::files;
        auto result = captures_.settle(work.number, work.ticket, std::move(physical));
        if (result.publish) {
            auto ref = std::move(*result.publish);
            auto published = snapshots_.apply(
                result.ledger, snapshots::PublishCapture{{std::move(result.pending), {ref}}});
            if (published.code == snapshots::Code::ok && std::get_if<bool>(&published.value) &&
                *std::get_if<bool>(&published.value))
                result.reply.reference = std::move(ref);
            else {
                result.reply.code = CaptureCode::publication_refused;
                result.reply.publication = published.code;
                // Physical publish succeeded but ownership did not. Preserve
                // the orphan for the fenced recovery sweep; never lie about it.
            }
            result.publish.reset();
        }
        return {std::move(result.reply), result.release_lifetime};
    }
    using ReapReply = snapshots::files::ReapReply;
    using ReapCode = snapshots::files::ReapCode;
    struct ReapWork {
        snapshots::LedgerNumber ledger{};
        std::vector<snapshots::files::RemovalTicket> expected{};
    };
    void start_reap_work(snapshots::LedgerNumber id,
                         BoundaryReceipt<ReapReply, ReapWork> receipt) noexcept {
        using namespace snapshots::files;
        auto root = snapshots_.location(id);
        if (root.code != snapshots::Code::ok) {
            receipt.deliver({ReapCode::ledger_refused, root.code});
            return;
        }
        auto claims = snapshots_.apply(id, snapshots::ClaimReap{});
        if (claims.code != snapshots::Code::ok) {
            receipt.deliver({ReapCode::ledger_refused, claims.code});
            return;
        }
        auto* batch = std::get_if<std::vector<snapshots::Claim>>(&claims.value);
        if (!batch) {
            auto disabled = snapshots_.apply(id, snapshots::Disable{});
            receipt.deliver({ReapCode::invariant, disabled.code});
            return;
        }
        if (batch->empty()) {
            receipt.deliver({ReapCode::ok});
            return;
        }
        std::vector<RemovalTicket> expected;
        expected.reserve(batch->size());
        for (auto const& claim : *batch)
            expected.push_back({claim.ticket, claim.ref.id});
        receipt.set_context(ReapWork{id, std::move(expected)});
        start_file_operation(RemoveBatch{std::move(root.value), std::move(*batch)},
                             FileReceiver<ReapReply, ReapWork, &GateLane::settle_reap_work>{
                                 this, std::move(receipt)});
    }
    [[nodiscard]] ReapReply settle_reap_work(ReapWork work, FileResult physical) noexcept {
        using namespace snapshots::files;
        ReapReply reply{ReapCode::ok};
        if (!physical.has_value()) {
            // FF creation/admission failures occurred before any file effect.
            auto failure = physical.error();
            reply.code = ReapCode::flow_failure;
            reply.flow_failure = failure.kind;
            reply.backend_status = failure.detail;
            for (auto ticket : work.expected)
                reply.removals.push_back({std::move(ticket)});
        } else {
            auto result = std::move(physical.value());
            reply.extent = result.extent;
            reply.backend_status = result.backend_status;
            reply.removals = std::move(result.removals);
            if (result.extent == WorkExtent::not_submitted)
                reply.code = ReapCode::submission_refused;
            else if (result.extent == WorkExtent::cancelled)
                reply.code = ReapCode::cancelled;
            else if (result.backend_status || !result.failure.ok())
                reply.code = ReapCode::invariant;
        }
        if (reply.removals.size() != work.expected.size() ||
            !std::equal(reply.removals.begin(), reply.removals.end(), work.expected.begin(),
                        [](RemovalResult const& result, RemovalTicket const& expected) {
                            return result.ticket == expected;
                        })) {
            // An unknown physical effect cannot authorize either resurrection
            // or retirement. Preserve the outstanding ticket and disable claims.
            auto disabled = snapshots_.apply(work.ledger, snapshots::Disable{});
            reply.code = ReapCode::invariant;
            reply.authority = disabled.code;
            return reply;
        }
        for (auto const& removal : reply.removals) {
            auto settled = snapshots_.apply(
                work.ledger, snapshots::Settle{{removal.ticket.ticket, removal.ticket.id,
                                                removal.attempted && removal.failure.ok()}});
            if (settled.code != snapshots::Code::ok) {
                reply.code = ReapCode::ledger_refused;
                reply.authority = settled.code;
            }
        }
        return reply;
    }
    using SweepReply = snapshots::files::SweepReply;
    struct SweepWork {
        snapshots::LedgerNumber ledger{};
        snapshots::SweepNumber ticket{};
    };
    void start_sweep_work(snapshots::LedgerNumber id,
                          BoundaryReceipt<SweepReply, SweepWork> receipt) noexcept {
        using namespace snapshots::files;
        if (captures_.has_ledger(id)) {
            receipt.deliver({ReapCode::ledger_refused, snapshots::Code::busy});
            return;
        }
        auto begun = snapshots_.begin_sweep(id);
        if (begun.code != snapshots::Code::ok) {
            receipt.deliver({ReapCode::ledger_refused, begun.code});
            return;
        }
        if (!begun.value) {
            receipt.deliver({ReapCode::ok});
            return;
        }
        auto plan = std::move(*begun.value);
        receipt.set_context(SweepWork{id, plan.number});
        start_file_operation(SweepJob{std::move(plan.root), std::move(plan.retained)},
                             FileReceiver<SweepReply, SweepWork, &GateLane::settle_sweep_work>{
                                 this, std::move(receipt)});
    }
    [[nodiscard]] SweepReply settle_sweep_work(SweepWork work, FileResult physical) noexcept {
        using namespace snapshots::files;
        SweepReply reply{ReapCode::ok};
        if (!physical.has_value()) {
            auto failure = physical.error();
            reply.code = ReapCode::flow_failure;
            reply.flow_failure = failure.kind;
            reply.backend_status = failure.detail;
        } else {
            auto result = std::move(physical.value());
            reply.extent = result.extent;
            reply.backend_status = result.backend_status;
            if (result.extent == WorkExtent::not_submitted)
                reply.code = ReapCode::submission_refused;
            else if (result.extent == WorkExtent::cancelled)
                reply.code = ReapCode::cancelled;
            else if (!result.sweep || result.backend_status) {
                reply.code = ReapCode::invariant;
                auto disabled = snapshots_.apply(work.ledger, snapshots::Disable{});
                reply.authority = disabled.code;
            } else {
                reply.evidence = std::move(*result.sweep);
                if (!reply.evidence.failure.ok())
                    reply.code = ReapCode::file_failure;
            }
        }
        auto settled = snapshots_.finish_sweep(work.ledger, work.ticket);
        if (settled.code != snapshots::Code::ok) {
            reply.code = ReapCode::ledger_refused;
            reply.authority = settled.code;
        }
        return reply;
    }
    using PreviewReply = snapshots::files::PreviewReply;
    struct PreviewWork {
        snapshots::LedgerNumber ledger{};
        std::optional<snapshots::OwnerKey> loan{};
    };
    void start_preview_work(snapshots::LedgerNumber id, snapshots::files::PreviewRequest request,
                            BoundaryReceipt<PreviewReply, PreviewWork> receipt) noexcept {
        using namespace snapshots::files;
        auto pinned = snapshots_.preview_pin(id, std::move(request.ref));
        if (pinned.code != snapshots::Code::ok) {
            receipt.deliver({ReapCode::ledger_refused, pinned.code});
            return;
        }
        auto access = std::move(pinned.value);
        receipt.set_context(PreviewWork{id, std::move(access.loan)});
        start_file_operation(
            PreviewJob{std::move(access.root), std::move(access.ref), request.budget},
            FileReceiver<PreviewReply, PreviewWork, &GateLane::settle_preview_work>{
                this, std::move(receipt)});
    }
    [[nodiscard]] PreviewReply settle_preview_work(PreviewWork work, FileResult physical) noexcept {
        using namespace snapshots::files;
        PreviewReply reply{ReapCode::ok};
        if (!physical.has_value()) {
            auto failure = physical.error();
            reply.code = ReapCode::flow_failure;
            reply.flow_failure = failure.kind;
            reply.backend_status = failure.detail;
        } else {
            auto result = std::move(physical.value());
            reply.extent = result.extent;
            reply.backend_status = result.backend_status;
            reply.failure = result.failure;
            if (result.extent == WorkExtent::not_submitted)
                reply.code = ReapCode::submission_refused;
            else if (result.extent == WorkExtent::cancelled)
                reply.code = ReapCode::cancelled;
            else if (!result.failure.ok())
                reply.code = ReapCode::file_failure;
            else if (!result.preview || result.backend_status)
                reply.code = ReapCode::invariant;
            else
                reply.value = std::move(result.preview);
        }
        if (!work.loan) {
            reply.code = ReapCode::invariant;
            return reply;
        }
        // No read lease crosses the suspension. The temporary *file owner*
        // stays installed until the physical read has actually joined.
        auto released = snapshots_.preview_release(work.ledger, std::move(*work.loan));
        if (released.code != snapshots::Code::ok) {
            reply.code = ReapCode::ledger_refused;
            reply.authority = released.code;
        } else
            reply.needs_reap = released.value;
        return reply;
    }
    [[nodiscard]] GateCode finish(GateTicketNumber ticket, bool abandon) noexcept {
        return command<GateCode>(
            [this, ticket, abandon](GateAuthority& owner) noexcept {
                auto before = owner.size();
                auto code = abandon ? owner.abandon(registry_access_.borrow_ro(), ticket)
                                    : owner.release(registry_access_.borrow_ro(), ticket);
                auto after = owner.size();
                return_credit(requests_shift, before - after);
                owner.publish_refusals();
                return code;
            },
            GateCode::closed, GateCode::full, completions_shift);
    }
    [[nodiscard]] GateCode force_stop() noexcept {
        if (!started_ || joined_)
            return exit_;
        admission_.fetch_or(stop, std::memory_order_acq_rel);
        if (init_ == GateCode::ok && executor_ && file_calls_.request_close(true)) {
            Executor::task_t stop_files([this]() noexcept {
                file_scope_->stop();
                file_execution_->stop();
                file_stopping_.store(true, std::memory_order_release);
                maybe_close_file_executor();
            });
            file_commit::require(executor_->try_dispatch_batch(&stop_files, 1) == 1);
        }
        if (uv_thread_join(&thread_) != 0) {
            std::fputs("native execution gate thread join failed\n", stderr);
            return GateCode::io_error;
        }
        joined_ = true;
        return exit_;
    }

    void maybe_close_file_executor() noexcept {
        if (!file_stopping_.load(std::memory_order_acquire) || file_calls_.pending() != 1)
            return;
        if (!file_replies_.closing())
            (void)file_replies_.request_close(true);
        if (file_replies_.pending() != 1 || file_join_scheduled_.exchange(true))
            return;
        Executor::task_t finish([this]() noexcept {
            file_replies_.release();
            file_calls_.release();
            executor_->close();
        });
        file_commit::require(executor_->try_dispatch_batch(&finish, 1) == 1);
    }
    template <class F> auto with_file_authority(F function) {
        return logical_.write([&](logical::StorePool& pool) {
            return file_registry_->write([&](file_registry::Registry& registry) {
                return file_helpers_->write([&](file_mutation::Intents& helpers) {
                    return function(pool, registry, helpers);
                });
            });
        });
    }

  public:
    explicit GateLane(std::size_t capacity, std::size_t worker_capacity = 0) noexcept
        : capacity_(capacity), worker_capacity_(worker_capacity),
          replies_(boundary_capacity(capacity, worker_capacity)),
          contexts_(boundary_capacity(capacity, worker_capacity)) {
        if (!capacity_ || capacity_ > max_capacity || worker_capacity_ > capacity_) {
            init_ = GateCode::invalid;
            return;
        }
        if (!replies_) {
            init_ = GateCode::full;
            return;
        }
        if (uv_thread_create(&thread_, &GateLane::thread_entry, this) != 0)
            return;
        started_ = true;
        ready_.acquire();
    }
    GateLane(GateLane const&) = delete;
    GateLane& operator=(GateLane const&) = delete;
    ~GateLane() {
        // An unjoined thread may still access this lane. A destructor cannot
        // recover from an OS join failure by destroying its borrowed storage.
        (void)force_stop();
        if (started_ && !joined_)
            std::terminate();
    }
    [[nodiscard]] GateCode status() const noexcept {
        return init_;
    }

    [[nodiscard]] GateCode retire() noexcept {
        return force_stop();
    }
    file_execution::Submission file_registry_submit(file_execution::Request request) noexcept {
        if (init_ != GateCode::ok)
            return {logical::Code::unavailable};
        return file_execution_->submit(std::move(request));
    }
    logical::Receipt<file_execution::Output>
    file_registry_take(file_execution::Ticket ticket) noexcept {
        if (init_ != GateCode::ok)
            return {logical::Code::unavailable};
        return file_execution_->take(ticket);
    }
    logical::Status file_registry_feedback(file_execution::Feedback input) noexcept {
        if (init_ != GateCode::ok)
            return {logical::Code::unavailable};
        return file_execution_->feedback(std::move(input));
    }
    [[nodiscard]] logical::Receipt<logical::StoreNumber> logical_create() noexcept {
        using R = logical::Receipt<logical::StoreNumber>;
        return command<R>([this](GateAuthority&) noexcept { return logical_.create(); },
                          R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    template <class F> logical::Code with_registry_scope(F function) {
        if (init_ != GateCode::ok)
            return logical::Code::unavailable;
        auto caller = uv_thread_self();
        if (uv_thread_equal(&caller, &thread_))
            return logical::Code::invalid;
        if (!reserve(requests_shift, capacity_))
            return closing() ? logical::Code::closed : logical::Code::full;
        if (!file_calls_.try_acquire()) {
            return_credit(requests_shift);
            return logical::Code::closed;
        }
        struct Pin {
            GateLane* owner;
            ~Pin() {
                owner->file_calls_.release();
                owner->return_credit(requests_shift);
                owner->maybe_close_file_executor();
            }
        } pin{this};
        auto access = file_scope_->acquire(
            &*executor_,
            {this, [](void* value) noexcept { return static_cast<GateLane*>(value)->closing(); },
             [](void*) noexcept {}});
        if (access.code != logical::Code::ok)
            return access.code;
        function();
        return logical::Code::ok;
    }
    template <class R, class F> [[nodiscard]] R file_registry_call(F fn) noexcept {
        return command<R>(
            [this, fn = std::move(fn)](GateAuthority&) mutable noexcept {
                if (file_scope_->health() != logical::Code::ok)
                    return R{file_scope_->health()};
                return logical_.write([&](logical::StorePool& pool) {
                    return file_registry_->write(
                        [&](file_registry::Registry& value) { return fn(value, pool); });
                });
            },
            R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    file_cancellation::Control file_registry_controller() const noexcept {
        return file_scope::Boundary::controller(this);
    }
    logical::Status file_registry_cancel(file_registry::Cancel request) noexcept {
        return file_registry_call<logical::Status>(
            [this, request = std::move(request)](file_registry::Registry& registry,
                                                 logical::StorePool&) {
                auto result = registry.cancel(request);
                if (result.code == logical::Code::ok && !result.value)
                    result.value = file_execution_->cancel(request);
                return result;
            });
    }
    logical::Receipt<file_commit::Result>
    file_registry_commit(file_commit::Request request) noexcept {
        return file_backend_call<file_commit::Operation>(std::move(request));
    }
    logical::Receipt<file_io::Result> file_registry_io(file_io::Request request) noexcept {
        return file_backend_call<file_io::Operation>(std::move(request));
    }
    logical::Receipt<file_text::Result> file_registry_text(file_text::Request request) noexcept {
        return file_backend_call<file_text::Operation>(std::move(request));
    }
    logical::Receipt<file_read::Result>
    file_registry_read_view(file_read::Request request) noexcept {
        using R = logical::Receipt<file_read::Result>;
        if (!file_registry_controller())
            return {logical::Code::invalid};
        return boundary_command<R>(
            [this, request = std::move(request),
             control = file_registry_controller()](auto receipt) mutable noexcept {
                auto check = [this](file_read::Request const* request) {
                    return logical_
                        .inspect<logical::Status>(
                            request->store,
                            [&](logical::Store const& store) {
                                auto code = file_read::preflight(&store, request);
                                return logical::Status{code, code == logical::Code::ok};
                            })
                        .code;
                };
                auto authorize = [this](file_read::Source const* source) {
                    return logical_.inspect<logical::Receipt<file_read::Authorization>>(
                        source->request.store, [&](logical::Store const& store) {
                            return file_read::authorize(&store, source);
                        });
                };
                auto publish = [this](file_read::Result const* result) {
                    return logical_.apply<logical::Status>(
                        result->source.request.store,
                        [&](logical::Store& store) { return file_read::publish(&store, result); });
                };
                auto sink = [receipt](R value) noexcept { receipt.deliver(std::move(value)); };
                file_read::start(&loop_, std::move(request), std::move(check), std::move(authorize),
                                 std::move(publish), std::move(sink), control);
            },
            [](bool stopped) { return R{stopped ? logical::Code::closed : logical::Code::full}; },
            logical_shift);
    }
    logical::Receipt<file_mutation::Result>
    file_registry_mutation(file_mutation::Request request) noexcept {
        using R = logical::Receipt<file_mutation::Result>;
        if (!file_registry_controller())
            return {logical::Code::invalid};
        return boundary_command<R>(
            [this, request = std::move(request),
             control = file_registry_controller()](auto receipt) mutable noexcept {
                auto authorization = [this](file_mutation::Context* value) {
                    return logical_.inspect<logical::Status>(
                        value->request.store, [&](logical::Store const& store) {
                            return file_mutation::authorize(&store, value);
                        });
                };
                auto admission = [this](file_mutation::Context* value) {
                    return logical_.inspect<logical::Status>(
                        value->request.store, [&](logical::Store const& store) {
                            return file_mutation::admit(&store, value);
                        });
                };
                auto publication = [this](file_mutation::Context* value) {
                    return logical_.apply<logical::Status>(
                        value->request.store, [&](logical::Store& store) {
                            return file_mutation::publish(&store, value);
                        });
                };
                auto sink = [this, receipt](R value) noexcept {
                    if (value.value.context && value.value.context->effect.work_started) {
                        auto const& result = *value.value.context;
                        file_registry_->write([&](file_registry::Registry& registry) noexcept {
                            return registry.retain_effect(
                                result.request.store,
                                {result.effect, static_cast<std::uint64_t>(result.failure),
                                 result.owner_code, result.plan.after_digest, result.plan.total});
                        });
                    }
                    receipt.deliver(std::move(value));
                };
                file_mutation::start(&loop_, std::move(request), std::move(authorization),
                                     std::move(admission), std::move(publication), std::move(sink),
                                     control);
            },
            [](bool stopped) { return R{stopped ? logical::Code::closed : logical::Code::full}; },
            logical_shift);
    }
    void retain_mutation(file_mutation::Context const& result, bool confirmed = false) noexcept {
        if (!confirmed && !result.effect.work_started)
            return;
        file_registry_->write([&](file_registry::Registry& registry) noexcept {
            return registry.retain_effect(
                result.request.store,
                {result.effect, static_cast<std::uint64_t>(result.failure), result.owner_code,
                 result.plan.after_digest, result.plan.total});
        });
    }
    logical::Receipt<file_mutation::Prepared>
    file_registry_helper_prepare(file_mutation::Request request) noexcept {
        using R = logical::Receipt<file_mutation::Prepared>;
        if (!file_registry_controller())
            return {logical::Code::invalid};
        return boundary_command<R>(
            [this, request = std::move(request),
             control = file_registry_controller()](auto receipt) mutable noexcept {
                auto authorization = [this](file_mutation::Context* value) {
                    return logical_.inspect<logical::Status>(
                        value->request.store, [&](logical::Store const& store) {
                            return file_mutation::authorize(&store, value);
                        });
                };
                auto admission = [this](file_mutation::Context* value) {
                    return logical_.inspect<logical::Status>(
                        value->request.store, [&](logical::Store const& store) {
                            return file_mutation::admit(&store, value);
                        });
                };
                auto prepared =
                    [this, receipt,
                     control](logical::Receipt<file_mutation::Result> input) mutable noexcept {
                        if (input.code != logical::Code::ok) {
                            receipt.deliver(R{input.code});
                            return;
                        }
                        auto held = file_helpers_->write([&](file_mutation::Intents& intents) {
                            return intents.hold(std::move(input.value), control);
                        });
                        if (held.code == logical::Code::ok && held.value.intent) {
                            file_helpers_->read([&](file_mutation::Intents const& intents) {
                                return intents.inspect(held.value.intent,
                                                       [this](file_mutation::Context const& value) {
                                                           retain_mutation(value);
                                                       });
                            });
                        }
                        receipt.deliver(std::move(held));
                    };
                file_mutation::prepare(&loop_, std::move(request), std::move(authorization),
                                       std::move(admission), std::move(prepared), control);
            },
            [](bool stopped) { return R{stopped ? logical::Code::closed : logical::Code::full}; },
            logical_shift);
    }
    logical::Receipt<file_mutation::Claimed>
    file_registry_helper_claim(std::uint64_t intent) noexcept {
        using R = logical::Receipt<file_mutation::Claimed>;
        if (!file_registry_controller())
            return {logical::Code::invalid};
        return command<R>(
            [this, intent, control = file_registry_controller()](GateAuthority&) mutable noexcept {
                auto admission = [this](file_mutation::Context* value) {
                    return logical_.inspect<logical::Status>(
                        value->request.store, [&](logical::Store const& store) {
                            return file_mutation::admit(&store, value);
                        });
                };
                auto claimed = file_helpers_->write([&](file_mutation::Intents& intents) {
                    return intents.claim(intent, &control, admission);
                });
                if (claimed.code == logical::Code::ok && claimed.value.accepted) {
                    file_helpers_->read([&](file_mutation::Intents const& intents) {
                        return intents.inspect(intent, [this](file_mutation::Context const& value) {
                            retain_mutation(value);
                        });
                    });
                }
                return claimed;
            },
            R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    logical::Receipt<file_mutation::Result>
    file_registry_helper_finish(file_mutation::HelperCompletion completion) noexcept {
        using R = logical::Receipt<file_mutation::Result>;
        if (!file_registry_controller())
            return {logical::Code::invalid};
        return command<R>(
            [this, completion,
             control = file_registry_controller()](GateAuthority&) mutable noexcept {
                auto output = file_helpers_->write([&](file_mutation::Intents& intents) {
                    return intents.finish(completion, &control);
                });
                if (output.code == logical::Code::ok) {
                    auto publication = [this](file_mutation::Context* value) {
                        return logical_.apply<logical::Status>(
                            value->request.store, [&](logical::Store& store) {
                                return file_mutation::publish(&store, value);
                            });
                    };
                    file_mutation::finalize(&output.value, std::move(publication));
                    if (output.value.context)
                        retain_mutation(*output.value.context, true);
                }
                return output;
            },
            R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    logical::Receipt<std::uint64_t> file_registry_helper_release() noexcept {
        using R = logical::Receipt<std::uint64_t>;
        if (!file_registry_controller())
            return {logical::Code::invalid};
        return command<R>(
            [this, control = file_registry_controller()](GateAuthority&) mutable noexcept {
                return file_helpers_->write([&](file_mutation::Intents& intents) -> R {
                    return {
                        logical::Code::ok,
                        intents.release(&control, [this](file_mutation::Context* value) noexcept {
                            if (!value->effect.work_started)
                                return;
                            auto publication = [this](file_mutation::Context* context) {
                                return logical_.apply<logical::Status>(
                                    context->request.store, [&](logical::Store& store) {
                                        return file_mutation::publish(&store, context);
                                    });
                            };
                            auto status = file_mutation::guard(publication, value);
                            if (status.code != logical::Code::ok)
                                value->owner_code = status.code;
                            retain_mutation(*value);
                        })};
                });
            },
            R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    template <class Operation>
    logical::Receipt<typename Operation::Result>
    file_backend_call(typename Operation::Request request) noexcept {
        using R = logical::Receipt<typename Operation::Result>;
        if (!file_registry_controller())
            return {logical::Code::invalid};
        return boundary_command<R>(
            [this, request = std::move(request),
             control = file_registry_controller()](auto receipt) mutable noexcept {
                auto sink = [receipt](R result) noexcept { receipt.deliver(std::move(result)); };
                file_backend::start<Operation>(
                    &loop_, std::move(request),
                    file_backend::Receiver<Operation, decltype(sink)>{std::move(sink)}, control);
            },
            [](bool stopped) { return R{stopped ? logical::Code::closed : logical::Code::full}; },
            logical_shift);
    }
    [[nodiscard]] logical::Status logical_retire(logical::StoreNumber id) noexcept {
        using R = logical::Status;
        return command<R>(
            [this, id](GateAuthority&) noexcept {
                if (file_execution_->uses_store(id))
                    return R{logical::Code::full, false};
                return logical_.retire(id);
            },
            R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    template <class R, class F>
    [[nodiscard]] R logical_call(logical::StoreNumber id, F fn) noexcept {
        return command<R>(
            [this, id, fn = std::move(fn)](GateAuthority&) mutable noexcept {
                return logical_.apply<R>(id, std::move(fn));
            },
            R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    template <class R, class F>
    [[nodiscard]] R logical_read(logical::StoreNumber id, F fn) noexcept {
        return command<R>(
            [this, id, fn = std::move(fn)](GateAuthority&) mutable noexcept {
                return logical_.inspect<R>(id, std::move(fn));
            },
            R{logical::Code::closed}, R{logical::Code::full}, logical_shift);
    }
    [[nodiscard]] snapshots::Receipt<snapshots::LedgerNumber>
    snapshot_create(std::string root) noexcept {
        using R = snapshots::Receipt<snapshots::LedgerNumber>;
        return command<R>(
            [this, root = std::move(root)](GateAuthority&) mutable noexcept {
                return snapshots_.create(std::move(root));
            },
            R{snapshots::Code::closed}, R{snapshots::Code::full}, logical_shift);
    }
    [[nodiscard]] snapshots::Status snapshot_retire(snapshots::LedgerNumber id) noexcept {
        using R = snapshots::Status;
        return command<R>(
            [this, id](GateAuthority&) noexcept {
                if (captures_.has_ledger(id))
                    return R{snapshots::Code::busy};
                return snapshots_.retire(id);
            },
            R{snapshots::Code::closed}, R{snapshots::Code::full}, logical_shift);
    }
    [[nodiscard]] CaptureReply
    snapshot_capture_begin(snapshots::LedgerNumber ledger,
                           snapshots::files::CaptureRequest request) noexcept {
        if (init_ != GateCode::ok || closing())
            return {CaptureCode::closed};
        // At most eight persistent capture credits; the remaining logical
        // command credits allow those captures to append, finish and abort.
        if (!reserve(logical_shift, 8))
            return {closing() ? CaptureCode::closed : CaptureCode::full};
        auto joined = boundary_command<CaptureCompletion, CaptureWork>(
            [this, ledger, request = std::move(request)](auto receipt) mutable noexcept {
                auto root = snapshots_.capture_location(ledger);
                if (root.code != snapshots::Code::ok) {
                    receipt.deliver({{root.code == snapshots::Code::busy ? CaptureCode::busy
                                                                         : CaptureCode::closed},
                                     true});
                    return;
                }
                start_capture_work(
                    captures_.begin(ledger, std::move(root.value), std::move(request)),
                    std::move(receipt), true);
            },
            [](bool stopped) {
                return CaptureCompletion{{stopped ? CaptureCode::closed : CaptureCode::full}, true};
            },
            logical_shift);
        if (joined.release_lifetime)
            return_credit(logical_shift);
        return std::move(joined.reply);
    }
    [[nodiscard]] CaptureReply
    snapshot_capture_apply(CaptureNumber number,
                           snapshots::files::CaptureCommand command_value) noexcept {
        auto joined = boundary_command<CaptureCompletion, CaptureWork>(
            [this, number,
             command_value = std::move(command_value)](auto receipt) mutable noexcept {
                start_capture_work(captures_.take(number, std::move(command_value)),
                                   std::move(receipt), false);
            },
            [number](bool stopped) {
                return CaptureCompletion{
                    {stopped ? CaptureCode::closed : CaptureCode::full, number}};
            },
            logical_shift);
        if (joined.release_lifetime)
            return_credit(logical_shift);
        return std::move(joined.reply);
    }
    [[nodiscard]] ReapReply snapshot_reap(snapshots::LedgerNumber ledger) noexcept {
        if (init_ != GateCode::ok || closing())
            return {ReapCode::closed};
        // Retain one maintenance credit across physical effects and exact
        // settlement. Capture credits alone are bounded to eight.
        if (!reserve(logical_shift, 12))
            return {closing() ? ReapCode::closed : ReapCode::full};
        auto result = boundary_command<ReapReply, ReapWork>(
            [this, ledger](auto receipt) mutable noexcept {
                start_reap_work(ledger, std::move(receipt));
            },
            [](bool stopped) { return ReapReply{stopped ? ReapCode::closed : ReapCode::full}; },
            logical_shift);
        return_credit(logical_shift);
        return result;
    }
    [[nodiscard]] SweepReply snapshot_sweep(snapshots::LedgerNumber ledger) noexcept {
        if (init_ != GateCode::ok || closing())
            return {ReapCode::closed};
        if (!reserve(logical_shift, 12))
            return {closing() ? ReapCode::closed : ReapCode::full};
        auto result = boundary_command<SweepReply, SweepWork>(
            [this, ledger](auto receipt) mutable noexcept {
                start_sweep_work(ledger, std::move(receipt));
            },
            [](bool stopped) { return SweepReply{stopped ? ReapCode::closed : ReapCode::full}; },
            logical_shift);
        return_credit(logical_shift);
        return result;
    }
    [[nodiscard]] PreviewReply snapshot_preview(snapshots::LedgerNumber ledger,
                                                snapshots::files::PreviewRequest request) noexcept {
        if (init_ != GateCode::ok || closing())
            return {ReapCode::closed};
        if (!reserve(logical_shift, 12))
            return {closing() ? ReapCode::closed : ReapCode::full};
        auto result = boundary_command<PreviewReply, PreviewWork>(
            [this, ledger, request = std::move(request)](auto receipt) mutable noexcept {
                start_preview_work(ledger, std::move(request), std::move(receipt));
            },
            [](bool stopped) { return PreviewReply{stopped ? ReapCode::closed : ReapCode::full}; },
            logical_shift);
        return_credit(logical_shift);
        return result;
    }
    [[nodiscard]] snapshots::Response snapshot_apply(snapshots::LedgerNumber id,
                                                     snapshots::Command request) noexcept {
        using R = snapshots::Response;
        return command<R>(
            [this, id, request = std::move(request)](GateAuthority&) mutable noexcept {
                return snapshots_.apply(id, std::move(request));
            },
            R{snapshots::Code::closed}, R{snapshots::Code::full}, logical_shift);
    }
    [[nodiscard]] GateSubmission submit(GateMode mode, int notify_fd, MountNumber mount = {}) {
        if (init_ != GateCode::ok)
            return {init_, {}};
        if (closing())
            return {GateCode::closed, {}};
        if (mode != GateMode::shared && mode != GateMode::exclusive)
            return {GateCode::invalid, {}};
        if (!reserve(requests_shift, capacity_))
            return {closing() ? GateCode::closed : GateCode::full, {}};
        int type = 0;
        socklen_t type_len = sizeof(type);
        if (::getsockopt(notify_fd, SOL_SOCKET, SO_TYPE, &type, &type_len) != 0 ||
            type != SOCK_STREAM) {
            return_credit(requests_shift);
            return {GateCode::invalid, {}};
        }
        int duplicate = ::fcntl(notify_fd, F_DUPFD_CLOEXEC, 0);
        if (duplicate < 0) {
            return_credit(requests_shift);
            return {GateCode::io_error, {}};
        }
#ifdef SO_NOSIGPIPE
        int no_sigpipe = 1;
        if (::setsockopt(duplicate, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) !=
            0) {
            ::close(duplicate);
            return_credit(requests_shift);
            return {GateCode::io_error, {}};
        }
#endif
        auto sink = std::make_unique<SocketNotice>(duplicate);
        auto ticket = next_ticket();
        if (!ticket.value) {
            return_credit(requests_shift);
            return {GateCode::unavailable, {}};
        }
        Task task{[this, ticket, mode, mount, sink = std::move(sink)]() mutable noexcept {
            auto before = authority_.size();
            auto code = authority_.request(registry_access_.borrow_ro(), ticket, mode,
                                           std::move(sink), mount);
            if (code != GateCode::ok && code != GateCode::invalid) {
                std::fprintf(stderr, "native execution gate reduction failed (status %d)\n",
                             static_cast<int>(code));
                auto shutdown = authority_.shutdown();
                if (shutdown != GateCode::ok)
                    std::fprintf(stderr, "native execution gate still holds leases (status %d)\n",
                                 static_cast<int>(shutdown));
            }
            return_credit(requests_shift, before + 1 - authority_.size());
            authority_.publish_refusals();
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            return_credit(requests_shift);
            return {GateCode::full, {}};
        }
        return {GateCode::ok, ticket};
    }
    [[nodiscard]] GateCode release(GateTicketNumber ticket) noexcept {
        return finish(ticket, false);
    }
    [[nodiscard]] GateCode abandon(GateTicketNumber ticket) noexcept {
        return finish(ticket, true);
    }
    [[nodiscard]] GateSnapshot snapshot() noexcept {
        return command<GateSnapshot>([](GateAuthority& owner) noexcept { return owner.snapshot(); },
                                     GateSnapshot{GateCode::closed}, GateSnapshot{GateCode::full},
                                     inspection_shift);
    }
    [[nodiscard]] MountReceipt prepare_mount() noexcept {
        return command<MountReceipt>(
            [this](GateAuthority&) noexcept { return registry_access_->prepare(); },
            {GateCode::closed, {}}, {GateCode::full, {}}, registry_shift);
    }
    [[nodiscard]] RegistryReceipt publish(RegistryUpdate update) noexcept {
        return command<RegistryReceipt>(
            [this, update = std::move(update)](GateAuthority&) noexcept {
                return registry_access_->publish(update);
            },
            {GateCode::closed}, {GateCode::full}, registry_shift);
    }
    [[nodiscard]] RegistryReceipt registry_snapshot() noexcept {
        return command<RegistryReceipt>(
            [this](GateAuthority&) noexcept { return registry_access_.borrow_ro()->snapshot(); },
            {GateCode::closed}, {GateCode::full}, registry_shift);
    }
    [[nodiscard]] GateCode admit_mount(MountNumber mount) noexcept {
        return command<GateCode>(
            [this, mount](GateAuthority&) noexcept {
                return registry_access_.borrow_ro()->admit(mount);
            },
            GateCode::closed, GateCode::full, registry_shift);
    }
    [[nodiscard]] GateCode activate_private(MountNumber mount) noexcept {
        return command<GateCode>(
            [this, mount](GateAuthority&) noexcept {
                return registry_access_->activate_private(mount);
            },
            GateCode::closed, GateCode::full, registry_shift);
    }
    [[nodiscard]] GateCode revoke_mount(MountNumber mount) noexcept {
        return command<GateCode>(
            [this, mount](GateAuthority&) noexcept { return registry_access_->revoke(mount); },
            GateCode::closed, GateCode::full, registry_shift);
    }
    [[nodiscard]] WorkerOffer prepare_worker(GateTicketNumber parent) noexcept {
        if (!worker_capacity_)
            return {GateCode::unavailable, {}};
        if (init_ != GateCode::ok || closing())
            return {GateCode::closed, {}};
        if (!reserve(workers_shift, worker_capacity_))
            return {closing() ? GateCode::closed : GateCode::full, {}};
        auto offer = command<WorkerOffer>(
            [this, parent](GateAuthority& gate) noexcept { return workers_.prepare(gate, parent); },
            {GateCode::closed, {}}, {GateCode::full, {}}, completions_shift);
        if (offer.code != GateCode::ok)
            return_credit(workers_shift);
        return offer;
    }
    [[nodiscard]] GateCode claim_worker(WorkerNumber worker) noexcept {
        return command<GateCode>(
            [this, worker](GateAuthority&) noexcept { return workers_.claim(worker); },
            GateCode::closed, GateCode::full, completions_shift);
    }
    [[nodiscard]] GateCode cancel_worker(WorkerNumber worker) noexcept {
        return command<GateCode>(
            [this, worker](GateAuthority&) noexcept { return workers_.cancel(worker); },
            GateCode::closed, GateCode::full, completions_shift);
    }
    [[nodiscard]] WorkerSettlement settle_worker(WorkerNumber worker,
                                                 WorkerObservation observation) noexcept {
        return command<WorkerSettlement>(
            [this, worker, observation](GateAuthority& gate) noexcept {
                auto receipt = workers_.settle(gate, worker, observation);
                if (receipt.code == GateCode::ok)
                    return_credit(workers_shift);
                return receipt;
            },
            {GateCode::closed}, {GateCode::full}, completions_shift);
    }
    [[nodiscard]] GateCode close() noexcept {
        if (init_ != GateCode::ok)
            return init_;
        std::uint64_t expected = 0;
        if (!admission_.compare_exchange_strong(expected, stop, std::memory_order_acq_rel))
            return (expected & stop) ? GateCode::closed : GateCode::busy;
        return force_stop();
    }
};
}
