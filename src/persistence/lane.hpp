#pragma once
#include "journal.hpp"
#include "reset_commit.hpp"
#include "pal_native/archive_calendar.hpp"
#include "async_slot.hpp"
#include "pal_native/archive_outbox.hpp"
#include "../execution/owner_cell.hpp"
#include "../detail/blocking_replies.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <atomic>
#include <semaphore>

namespace pal::native_v1::persistence {
struct BoundArchiveReceipt {
    Failure checkpoint{};
    std::optional<archive_outbox::ReconcileReceipt> archive{};
    std::optional<snapshot_retirement::Settlement> cleanup{};
};
using ArchiveValue =
    std::variant<archive_outbox::ReconcileReceipt, archive_outbox::Receipt,
                 archive_outbox::Inventory, BoundArchiveReceipt, ResetStorageReceipt>;
using ArchiveTaken = TypedTaken<ArchiveValue>;
// Dedicated FF storage lane: disk fsync and mmap replay cannot stall the
// resident or execution owner. All journal values and the scoped Lease
// authority live on this single consumer. Producer holds only a receipt.
class Lane {
    using Cell = execution::OwnerCell<Journal>;
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    struct Start {
        std::string root;
        Key key;
        bool read_only;
    };
    const std::string archive_root_;
    const bool archive_allowed_;
    std::optional<Start> start_;
    std::unique_ptr<AsyncTransport> async_;
    std::unique_ptr<TypedAsyncTransport<ArchiveValue>> archive_async_;
    // Created and destroyed only on the storage producer lane, on demand.
    std::unique_ptr<archive_outbox::Owner> archive_owner_;
    // Bounded FIFO of intermediate round checkpoints. The producer admits and
    // joins; all save/sequence/failure mutation happens inside lane tasks.
    struct RoundQueueState {
        static constexpr unsigned capacity = 64;
        std::atomic<unsigned> queued{0};
        std::atomic<bool> active{false}, failed{false};
        std::uint64_t sequence{};
        Failure first_error{};
    };
    std::unique_ptr<RoundQueueState> round_queue_;

    ::pal::native_v1::detail::BlockingReplies<32, 256> replies_;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    std::unique_ptr<Cell> cell_;
    Failure init_{Code::unavailable};
    bool started_ = false;
    static void entry(void* raw) noexcept {
        static_cast<Lane*>(raw)->run();
    }
    void run() noexcept {
        if (auto error = uv_loop_init(&loop_); error != 0) {
            init_.system = error;
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 128, 16);
        if (executor_->error() != 0) {
            init_.system = executor_->error();
            executor_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        cell_ = std::make_unique<Cell>(std::move(start_->root), std::move(start_->key),
                                       start_->read_only);
        start_.reset();
        init_ = {};
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        archive_owner_.reset();
        cell_->write([](Journal& journal) { journal.close(); });
        cell_.reset();
        if (uv_loop_close(&loop_) != 0)
            std::fputs("native journal FF loop close failed\n", stderr);
    }
    template <class F> Reply dispatch(F fn) noexcept {
        if (!init_.ok())
            return {init_};
        if (async_)
            return {{Code::unavailable}};
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return {{Code::busy}};
        Task task{[this, ticket = *ticket, fn = std::move(fn)]() mutable noexcept {
            replies_.complete(ticket, cell_->write(std::move(fn)));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return {{Code::busy}};
        }
        return replies_.take<Reply>(*ticket);
    }
    template <class F> Admission submit_raw(F fn) noexcept {
        if (!init_.ok())
            return {init_};
        if (!async_ || !archive_async_)
            return {{Code::unavailable}};
        // Both command families share one producer. Admit only one outstanding
        // physical effect, so either receiver owns the entire exact join.
        auto archive_idle = archive_async_->preview();
        if (!archive_idle.failure.ok())
            return archive_idle;
        auto admission = async_->preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket, fn = std::move(fn)]() mutable noexcept {
            async_->complete(ticket, cell_->write(std::move(fn)));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{Code::busy}};
        // No caller can take until this owner-local admission returns. The
        // FF task may already publish; it never reads or changes the slot.
        if (!async_->admit(ticket)) {
            std::fputs("native journal admitted receipt lost its slot\n", stderr);
            std::terminate();
        }
        return admission;
    }
    template <class F> Admission submit(F fn) noexcept {
        if (round_queue_->active.load(std::memory_order_acquire))
            return {{Code::busy}};
        return submit_raw(std::move(fn));
    }
    template <class F> Admission submit_round_barrier(F fn) noexcept {
        if (!init_.ok())
            return {init_};
        if (!async_ || !archive_async_)
            return {{Code::unavailable}};
        auto archive_idle = archive_async_->preview();
        if (!archive_idle.failure.ok())
            return archive_idle;
        auto admission = async_->preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket, fn = std::move(fn)]() mutable noexcept {
            async_->complete(ticket, cell_->write(std::move(fn)));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{Code::busy}};
        if (!async_->admit(ticket)) {
            std::fputs("native journal admitted receipt lost its slot\n", stderr);
            std::terminate();
        }
        return admission;
    }

  public:
    Lane(std::string root, Key key, bool read_only, bool async_mode = false)
        : archive_root_(root), archive_allowed_(!read_only),
          start_(Start{std::move(root), std::move(key), read_only}), replies_(async_mode ? 0 : 32),
          round_queue_(new(std::nothrow) RoundQueueState()) {
        if (!round_queue_) {
            init_.system = UV_ENOMEM;
            return;
        }
        if (!async_mode && !replies_) {
            init_.system = UV_ENOMEM;
            return;
        }
        if (async_mode) {
            async_ = std::make_unique<AsyncTransport>();
            init_ = async_->status();
            if (!init_.ok())
                return;
            archive_async_ = std::make_unique<TypedAsyncTransport<ArchiveValue>>();
            init_ = archive_async_->status();
            if (!init_.ok())
                return;
            init_ = {Code::unavailable};
        }
        if (auto error = uv_thread_create(&thread_, entry, this); error != 0) {
            init_.system = error;
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    Lane(Lane const&) = delete;
    Lane& operator=(Lane const&) = delete;
    ~Lane() {
        // Destruction is after the binding's last active call. FF drains
        // admitted work, then the native owner destroys its key and state.
        if (started_) {
            if (executor_)
                executor_->close();
            if (uv_thread_join(&thread_) != 0)
                std::terminate();
        }
        if (async_)
            async_->after_producer_join();
        if (archive_async_)
            archive_async_->after_producer_join();
    }
    [[nodiscard]] Reply read(SnapshotReadView view = SnapshotReadView::durable) noexcept {
        return dispatch([view](Journal& journal) { return journal.read(view); });
    }
    [[nodiscard]] Reply save(PackedValue value, bool rebase) noexcept {
        return dispatch([value = std::move(value), rebase](Journal& journal) mutable {
            return journal.save(std::move(value), rebase);
        });
    }
    [[nodiscard]] Reply save_history(HistoryShellValue shell, PackedValue history,
                                     bool rebase) noexcept {
        return dispatch([shell = std::move(shell), history = std::move(history),
                         rebase](Journal& journal) mutable {
            return journal.save_history(std::move(shell), std::move(history), rebase);
        });
    }
    [[nodiscard]] Reply save_history_metadata(HistoryShellValue shell, PackedValue history,
                                              memory_metadata::WriteQuery metadata,
                                              bool rebase) noexcept {
        return dispatch([shell = std::move(shell), history = std::move(history),
                         metadata = std::move(metadata), rebase](Journal& journal) mutable {
            return journal.save_history(std::move(shell), std::move(history), rebase,
                                        std::move(metadata));
        });
    }
    [[nodiscard]] Reply reset(PackedValue value) noexcept {
        return dispatch([value = std::move(value)](Journal& journal) mutable {
            return journal.reset(std::move(value));
        });
    }
    [[nodiscard]] Admission
    submit_read(SnapshotReadView view = SnapshotReadView::durable) noexcept {
        return submit([view](Journal& journal) { return journal.read(view); });
    }
    [[nodiscard]] Admission submit_save(PackedValue value, bool rebase) noexcept {
        return submit([value = std::move(value), rebase](Journal& journal) mutable {
            return journal.save(std::move(value), rebase);
        });
    }
    [[nodiscard]] Admission submit_history(HistoryShellValue shell, PackedValue history,
                                           bool rebase) noexcept {
        return submit([shell = std::move(shell), history = std::move(history),
                       rebase](Journal& journal) mutable {
            return journal.save_history(std::move(shell), std::move(history), rebase);
        });
    }
    using InboxCommit = background::Acknowledgement (*)(std::string,
                                                        std::vector<std::string>) noexcept;
    // Admit one intermediate round capture into the storage-lane FIFO. Returns
    // busy when the bounded queue is full, faulted or closed so the caller can
    // fall back to the ordinary joined save as backpressure.
    [[nodiscard]] Failure submit_round_queued(HistoryShellValue shell, PackedValue history,
                                              memory_metadata::WriteQuery metadata) noexcept {
        if (!init_.ok() || !async_ || !archive_async_ || !round_queue_)
            return {Code::unavailable};
        auto* query = std::get_if<SnapshotShellQuery>(&shell.value);
        if (!query || !query->identity.sequence)
            return {Code::invalid};
        if (round_queue_->failed.load(std::memory_order_acquire))
            return {Code::busy};
        bool const first = !round_queue_->active.load(std::memory_order_acquire);
        if (first) {
            round_queue_->sequence = query->identity.sequence - 1;
            round_queue_->first_error = {};
            round_queue_->failed.store(false, std::memory_order_release);
            round_queue_->active.store(true, std::memory_order_release);
        }
        if (round_queue_->queued.fetch_add(1, std::memory_order_acq_rel) >=
            RoundQueueState::capacity) {
            round_queue_->queued.fetch_sub(1, std::memory_order_acq_rel);
            if (first)
                round_queue_->active.store(false, std::memory_order_release);
            return {Code::busy};
        }
        Task task{[this, shell = std::move(shell), history = std::move(history),
                   metadata = std::move(metadata)]() mutable noexcept {
            auto& queue = *round_queue_;
            if (queue.first_error.ok()) {
                std::get<SnapshotShellQuery>(shell.value).identity.sequence = queue.sequence + 1;
                auto reply = cell_->write([&](Journal& journal) {
                    return journal.save_history(std::move(shell), std::move(history), false,
                                                std::move(metadata));
                });
                if (reply.failure.ok())
                    queue.sequence = reply.sequence;
                else {
                    queue.first_error = reply.failure;
                    queue.failed.store(true, std::memory_order_release);
                }
            }
            queue.queued.fetch_sub(1, std::memory_order_acq_rel);
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            round_queue_->queued.fetch_sub(1, std::memory_order_acq_rel);
            if (first)
                round_queue_->active.store(false, std::memory_order_release);
            return {Code::busy};
        }
        return {};
    }
    // Join every previously queued round write without appending a new delta.
    // The task is ordered after them on the same single-producer FF executor.
    [[nodiscard]] Admission submit_round_flush() noexcept {
        if (!init_.ok() || !async_ || !archive_async_ || !round_queue_)
            return {{Code::unavailable}};
        if (!round_queue_->active.load(std::memory_order_acquire))
            return {{Code::busy}};
        auto archive_idle = archive_async_->preview();
        if (!archive_idle.failure.ok())
            return archive_idle;
        auto admission = async_->preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket]() noexcept {
            Reply reply{};
            reply.failure = round_queue_->first_error;
            reply.sequence = round_queue_->sequence;
            async_->complete(ticket, std::move(reply));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{Code::busy}};
        if (!async_->admit(ticket)) {
            std::fputs("native journal admitted receipt lost its slot\n", stderr);
            std::terminate();
        }
        return admission;
    }
    // Producer-side reset after the joined barrier/flush or its failed join
    // has drained every queued task; no lane task reads these fields after.
    [[nodiscard]] Failure finish_round_queue() noexcept {
        if (!round_queue_ || !round_queue_->active.load(std::memory_order_acquire))
            return {Code::invalid};
        if (round_queue_->queued.load(std::memory_order_acquire) != 0)
            return {Code::busy};
        round_queue_->active.store(false, std::memory_order_release);
        round_queue_->failed.store(false, std::memory_order_release);
        round_queue_->first_error = {};
        round_queue_->sequence = 0;
        return {};
    }
    [[nodiscard]] Admission submit_history_metadata(HistoryShellValue shell, PackedValue history,
                                                    memory_metadata::WriteQuery metadata,
                                                    bool rebase,
                                                    InboxCommit commit = nullptr) noexcept {
        if (round_queue_->active.load(std::memory_order_acquire)) {
            return submit_round_barrier(
                [this, shell = std::move(shell), history = std::move(history),
                 metadata = std::move(metadata), rebase, commit](Journal& journal) mutable {
                    auto& queue = *round_queue_;
                    if (!queue.first_error.ok())
                        return Reply{queue.first_error};
                    std::get<SnapshotShellQuery>(shell.value).identity.sequence =
                        queue.sequence + 1;
                    auto ids = commit ? metadata.background_ids : std::vector<std::string>{};
                    auto reply = journal.save_history(std::move(shell), std::move(history), rebase,
                                                      std::move(metadata));
                    if (reply.failure.ok() && !ids.empty())
                        reply.inbox = commit(archive_root_, std::move(ids));
                    if (reply.failure.ok())
                        queue.sequence = reply.sequence;
                    else {
                        queue.first_error = reply.failure;
                        queue.failed.store(true, std::memory_order_release);
                    }
                    return reply;
                });
        }
        return submit([this, shell = std::move(shell), history = std::move(history),
                       metadata = std::move(metadata), rebase, commit](Journal& journal) mutable {
            auto ids = commit ? metadata.background_ids : std::vector<std::string>{};
            auto reply = journal.save_history(std::move(shell), std::move(history), rebase,
                                              std::move(metadata));
            // Keep the checkpoint receipt intact. A failed inbox ACK leaves retry
            // debt in that exact durable snapshot and must never resubmit the save.
            if (reply.failure.ok() && !ids.empty())
                reply.inbox = commit(archive_root_, std::move(ids));
            return reply;
        });
    }
    [[nodiscard]] Admission submit_reset(PackedValue value) noexcept {
        return submit([value = std::move(value)](Journal& journal) mutable {
            return journal.reset(std::move(value));
        });
    }
    [[nodiscard]] int wake_fd() const noexcept {
        return async_ && init_.ok() ? async_->fd() : -1;
    }
    [[nodiscard]] Taken take(JournalNumber ticket) noexcept {
        return async_ && init_.ok() ? async_->take(ticket) : Taken{{Code::unavailable}};
    }

  private:
    // Producers only: bind the durable ledger once, retaining no failed key
    // admission. Stage may create a pristine ledger; target/reconcile may not.
    archive_outbox::Receipt bind_archive(bool write) noexcept {
        if (archive_owner_)
            return archive_owner_->status();
        auto candidate = std::make_unique<archive_outbox::Owner>(archive_root_, write);
        auto status = candidate->status();
        if (status.code == archive_outbox::Code::ok)
            archive_owner_ = std::move(candidate);
        return status;
    }
    template <class F> Admission submit_archive_effect(F fn, bool mutates = true) noexcept {
        if (!init_.ok())
            return {init_};
        if (round_queue_->active.load(std::memory_order_acquire))
            return {{Code::busy}};
        if ((mutates && !archive_allowed_) || !async_ || !archive_async_)
            return {{Code::unavailable}};
        auto journal_idle = async_->preview();
        if (!journal_idle.failure.ok())
            return journal_idle;
        auto admission = archive_async_->preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket, fn = std::move(fn)]() mutable noexcept {
            archive_async_->complete(ticket, ArchiveValue(fn()));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{Code::busy}};
        if (!archive_async_->admit(ticket))
            std::terminate();
        return admission;
    }

    archive_outbox::ReconcileReceipt reconcile_archive(archive_outbox::ReconcileQuery input) {
        if (!archive_owner_) {
            auto found = archive_outbox::inventory(archive_root_);
            if (found.receipt.code != archive_outbox::Code::ok)
                return {archive_outbox::ReconcileStage::admission, found.receipt};
            if (found.names.empty())
                return {};
            auto status = bind_archive(false);
            if (status.code != archive_outbox::Code::ok)
                return {archive_outbox::ReconcileStage::admission, status};
        }
        return archive_owner_->reconcile_current(std::move(input));
    }

  public:
    [[nodiscard]] Admission submit_archive(archive_outbox::ReconcileQuery query) noexcept {
        return submit_archive_effect([this, input = std::move(query)]() mutable {
            return reconcile_archive(std::move(input));
        });
    }
    [[nodiscard]] Admission
    submit_bound_archive(std::uint64_t sequence, archive_outbox::ReconcileQuery query,
                         std::optional<snapshot_retirement::Plan> cleanup = {}) noexcept {
        return submit_archive_effect([this, sequence, input = std::move(query),
                                      cleanup =
                                          std::move(cleanup)]() mutable -> BoundArchiveReceipt {
            return cell_->write([this, sequence, input = std::move(input),
                                 cleanup = std::move(cleanup)](
                                    Journal& journal) mutable -> BoundArchiveReceipt {
                auto guard = journal.guard_checkpoint(sequence);
                if (!guard.failure.ok())
                    return {guard.failure};
                auto joined = reconcile_archive(std::move(input));
                auto released = guard.value.close();
                BoundArchiveReceipt result{
                    released ? Failure{Code::cleanup, released, Extent::not_applied, released}
                             : Failure{},
                    std::move(joined)};
                if (cleanup && result.checkpoint.ok() && reset_archive_complete(*result.archive))
                    result.cleanup =
                        journal.settle_snapshot_retirements(sequence, std::move(*cleanup));
                return result;
            });
        });
    }
    // A deliberate state-only reset uses one outstanding physical FF receipt.
    // The old head remains authoritative until the archive target is durable
    // and the new full checkpoint has passed the journal's own CAS.
    [[nodiscard]] Admission submit_reset_commit(ResetStorageCommand command) noexcept {
        return submit_archive_effect([this,
                                      input = std::move(command)]() mutable -> ResetStorageReceipt {
            return cell_->write([this, input = std::move(input)](
                                    Journal& journal) mutable -> ResetStorageReceipt {
                using E = ResetCommitMachine::Event;
                ResetCommitMachine phase;
                ResetStorageReceipt result;
                if (!input.sequence ||
                    input.sequence == std::numeric_limits<std::uint64_t>::max() ||
                    input.source.incarnation.empty() || input.successor.empty() ||
                    input.source.incarnation == input.successor ||
                    input.archive.operation.empty()) {
                    result.source_guard = {Code::invalid};
                    (void)phase.dispatch<E::Fail>();
                    result.phase = phase.state();
                    return result;
                }
                auto source = journal.guard_checkpoint(input.sequence);
                result.source_guard = source.failure;
                auto release_source = [&] {
                    if (auto error = source.value.close())
                        result.source_release = {Code::cleanup, error, Extent::not_applied, error};
                };
                auto failed = [&]() -> ResetStorageReceipt {
                    release_source();
                    (void)phase.dispatch<E::Fail>();
                    result.phase = phase.state();
                    return std::move(result);
                };
                if (!source.failure.ok() || !phase.dispatch<E::Guard>())
                    return failed();
                result.prior = reconcile_archive({std::move(input.source), true});
                if (!reset_archive_complete(*result.prior) || !phase.dispatch<E::Prior>())
                    return failed();
                // The prior publication requires the guarded old head. Staging is
                // only a prepared outbox record and may initialize the layout under
                // its own exclusive core-directory fence. Release the shared guard
                // first; the eventual journal save rechecks the original cursor.
                release_source();
                if (!result.source_release.ok())
                    return failed();
                auto operation = input.archive.operation;
                auto status = bind_archive(true);
                result.staged =
                    status.code == archive_outbox::Code::ok
                        ? archive_owner_->stage_current({std::move(input.archive), true})
                        : status;
                if (!reset_archive_committed(*result.staged) || !phase.dispatch<E::Stage>())
                    return failed();
                auto time = archive_calendar::now();
                result.targeted =
                    time ? archive_owner_->set_reset_target(
                               {std::move(operation), input.successor, time->epoch_seconds})
                         : archive_outbox::Receipt{archive_outbox::Code::unavailable};
                if (!reset_archive_committed(*result.targeted) || !phase.dispatch<E::Target>())
                    return failed();
                result.saved =
                    journal.save_history(std::move(input.shell), std::move(input.history), true,
                                         std::move(input.metadata));
                if (!result.saved->failure.ok() || !result.saved->changed ||
                    result.saved->sequence != input.sequence + 1 || !phase.dispatch<E::Commit>())
                    return failed();
                auto successor = journal.guard_checkpoint(result.saved->sequence);
                result.target_guard = successor.failure;
                if (!successor.failure.ok())
                    return failed();
                result.reconciled = reconcile_archive({{std::move(input.successor), {}, {}}, true});
                if (auto error = successor.value.close())
                    result.target_release = {Code::cleanup, error, Extent::not_applied, error};
                if (!reset_archive_complete(*result.reconciled) || !result.target_release.ok() ||
                    !phase.dispatch<E::Reconcile>())
                    return failed();
                result.phase = phase.state();
                if (input.cleanup)
                    result.cleanup = journal.settle_snapshot_retirements(result.saved->sequence,
                                                                         std::move(*input.cleanup));
                return result;
            });
        });
    }
    [[nodiscard]] Admission submit_archive_stage(archive_outbox::Stage command) noexcept {
        return submit_archive_effect([this, value = std::move(command)]() mutable {
            auto status = bind_archive(true);
            return status.code == archive_outbox::Code::ok ? archive_owner_->stage(std::move(value))
                                                           : status;
        });
    }
    [[nodiscard]] Admission
    submit_archive_prepared(archive_outbox::PreparedStage command) noexcept {
        return submit_archive_effect([this, value = std::move(command)]() mutable {
            auto status = bind_archive(true);
            return status.code == archive_outbox::Code::ok
                       ? archive_owner_->stage_prepared(std::move(value))
                       : status;
        });
    }
    [[nodiscard]] Admission submit_archive_current(archive_outbox::PreparedStage command) noexcept {
        return submit_archive_effect([this, value = std::move(command)]() mutable {
            auto status = bind_archive(true);
            return status.code == archive_outbox::Code::ok
                       ? archive_owner_->stage_current(std::move(value))
                       : status;
        });
    }
    [[nodiscard]] Admission submit_archive_target(archive_outbox::ResetTarget command) noexcept {
        return submit_archive_effect(
            [this, value = std::move(command)]() mutable -> archive_outbox::Receipt {
                if (!archive_owner_) {
                    auto found = archive_outbox::inventory(archive_root_);
                    if (found.receipt.code != archive_outbox::Code::ok)
                        return found.receipt;
                    if (found.names.empty())
                        return {archive_outbox::Code::missing};
                }
                auto status = bind_archive(false);
                return status.code == archive_outbox::Code::ok
                           ? archive_owner_->set_reset_target(std::move(value))
                           : status;
            });
    }
    [[nodiscard]] Admission submit_archive_inventory() noexcept {
        return submit_archive_effect([this] { return archive_outbox::inventory(archive_root_); },
                                     false);
    }
    [[nodiscard]] int archive_wake_fd() const noexcept {
        return archive_async_ && init_.ok() ? archive_async_->fd() : -1;
    }
    [[nodiscard]] ArchiveTaken take_archive(JournalNumber ticket) noexcept {
        return archive_async_ && init_.ok() ? archive_async_->take(ticket)
                                            : ArchiveTaken{{Code::unavailable}};
    }
    [[nodiscard]] Failure close_async() noexcept {
        if (!async_ || !archive_async_)
            return {Code::unavailable};
        auto journal = async_->can_close(), archive = archive_async_->can_close();
        if (!journal.ok())
            return journal;
        if (!archive.ok())
            return archive;
        if (auto closed = async_->close(); !closed.ok())
            return closed;
        return archive_async_->close();
    }
    [[nodiscard]] Failure status() const noexcept {
        return init_;
    }
};
}
