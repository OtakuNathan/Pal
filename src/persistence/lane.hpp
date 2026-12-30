#pragma once
#include "pal_native/bind_once.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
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
#include "../detail/notification.hpp"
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
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    struct Start {
        std::string root;
        Key key;
        bool read_only;
    };
    // Construct on the physical owner and keep one writer lineage until join.
    // Each expression takes scoped write access. FF tasks carry values only.
    struct Cell {
        Journal journal;
        lease::access::exclusive_access<Journal> writer;
        Cell(std::string root, Key key, bool read_only)
            : journal(transfer::move(root), transfer::move(key), read_only),
              writer(lease::access::make_rw(journal)) {}
        Cell(Cell const&) = delete;
        Cell(Cell&&) = delete;
    };
    const std::string archive_root_;
    const bool archive_allowed_;
    flux_foundry::inplace_t<Start> start_;
    std::unique_ptr<AsyncTransport> async_;
    std::unique_ptr<TypedAsyncTransport<ArchiveValue>> archive_async_;
    // Created and destroyed only on the storage producer lane, on demand.
    std::optional<archive_outbox::Owner> archive_owner_;
    // Bounded FIFO of intermediate round checkpoints. The producer admits and
    // joins; all save/sequence/failure mutation happens inside lane tasks.
    struct RoundQueueState {
        static constexpr unsigned capacity = 64;
        detail::LaneCredits<capacity> slots;
        // Only the submitting owner observes active. The producer reports
        // failures asynchronously. It alone modifies the sequence and receipt
        // until the joined barrier returns all credits.
        detail::Notification active;
        detail::Notification failed;
        std::uint64_t sequence{};
        std::optional<Failure> first_error;
    };
    std::unique_ptr<RoundQueueState> round_queue_;

    ::pal::native_v1::detail::BlockingReplies<32, 256> replies_;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    std::optional<Cell> cell_;
    std::optional<Failure> init_{Failure{Code::unavailable}};
    bool started_ = false;
    static void entry(Lane* self) noexcept {
        self->run();
    }
    void run() noexcept {
        if (auto error = uv_loop_init(&loop_); error != 0) {
            init_->system = error;
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 128, 16);
        if (executor_->error() != 0) {
            init_->system = executor_->error();
            executor_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        auto input = start_.steal();
        auto read_only = input.read_only;
        auto root = std::exchange(input.root, {});
        cell_.emplace(transfer::move(root), transfer::move(input).key, read_only);
        init_.emplace();
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        archive_owner_.reset();
        cell_->writer->close();
        cell_.reset();
        if (uv_loop_close(&loop_) != 0)
            std::fputs("native journal FF loop close failed\n", stderr);
    }
    template <class F> Reply dispatch(F fn) noexcept {
        if (!init_->ok())
            return {*init_};
        if (async_)
            return {{Code::unavailable}};
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return {{Code::busy}};
        Task task{ff_static::bind_once(
            [this, ticket = *ticket](auto fn) noexcept { replies_.complete(ticket, fn()); },
            transfer::move(fn))};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return {{Code::busy}};
        }
        return replies_.take<Reply>(*ticket);
    }
    template <class F> Admission submit_raw(F fn) noexcept {
        if (!init_->ok())
            return {*init_};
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
        Task task{ff_static::bind_once(
            [this, ticket](auto fn) noexcept { async_->complete(ticket, fn()); },
            transfer::move(fn))};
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
        if (round_queue_ && round_queue_->active.sent())
            return {{Code::busy}};
        return submit_raw(transfer::move(fn));
    }
    template <class F> Admission submit_round_barrier(F fn) noexcept {
        return submit_raw(transfer::move(fn));
    }
    // One command value per handoff. A closure owns the FF slot until it
    // runs or is refused. No Lease or caller address crosses dispatch.
    struct HistoryWrite {
        HistoryShellValue shell;
        PackedValue capture;
        std::optional<memory_metadata::WriteQuery> metadata;
        bool rebase;
    };
    static HistoryWrite history_write(HistoryShellValue shell, PackedValue capture,
                                      std::optional<memory_metadata::WriteQuery> metadata,
                                      bool rebase) noexcept {
        return {transfer::move(shell), transfer::move(capture), transfer::move(metadata), rebase};
    }
    using InboxAck = background::Acknowledgement (*)(std::string,
                                                     std::vector<std::string>) noexcept;
    Reply persist(HistoryWrite input, bool queued, InboxAck commit) {
        if (queued) {
            if (round_queue_->first_error)
                return {*round_queue_->first_error};
            auto* query = std::get_if<SnapshotShellQuery>(&input.shell);
            if (!query)
                return {{Code::invalid}};
            query->identity.sequence = round_queue_->sequence + 1;
        }
        auto ids =
            commit && input.metadata ? input.metadata->background_ids : std::vector<std::string>{};
        auto reply = cell_->writer->save_history(std::exchange(input.shell, {}),
                                                 std::exchange(input.capture, {}), input.rebase,
                                                 std::exchange(input.metadata, {}));
        if (queued) {
            if (reply.failure.ok())
                round_queue_->sequence = reply.sequence;
            else {
                round_queue_->first_error.emplace(reply.failure);
                round_queue_->failed.notify();
            }
        }
        // The durable checkpoint remains committed even if inbox ACK fails.
        // Its existing background IDs are the exact outstanding retry debt.
        if (!reply.failure.ok() || ids.empty())
            return reply;
        auto ack = commit(archive_root_, transfer::move(ids));
        return {reply.failure,      reply.sequence,
                reply.last_bytes,   std::exchange(reply.runtime_spec_hash, {}),
                reply.changed,      std::exchange(reply.snapshot, {}),
                transfer::move(ack)};
    }

    auto save_work(PackedValue value, bool rebase) noexcept {
        return ff_static::bind_once(
            [this, rebase](PackedValue input) {
                return cell_->writer->save(transfer::move(input), rebase);
            },
            transfer::move(value));
    }
    auto reset_work(PackedValue value) noexcept {
        return ff_static::bind_once(
            [this](PackedValue input) { return cell_->writer->reset(transfer::move(input)); },
            transfer::move(value));
    }
    auto history_work(HistoryWrite input, bool queued, InboxAck commit) noexcept {
        return ff_static::bind_once(
            [this, queued, commit](HistoryWrite command) {
                return persist(transfer::move(command), queued, commit);
            },
            transfer::move(input));
    }

  public:
    Lane(std::string root, Key key, bool read_only, bool async_mode)
        : archive_root_(root), archive_allowed_(!read_only),
          start_(Start{transfer::move(root), transfer::move(key), read_only}),
          async_(async_mode ? storage::try_owner<AsyncTransport>() : nullptr),
          archive_async_(async_mode ? storage::try_owner<TypedAsyncTransport<ArchiveValue>>()
                                    : nullptr),
          round_queue_(storage::try_owner<RoundQueueState>()), replies_(async_mode ? 0 : 32) {
        if (!round_queue_) {
            init_->system = UV_ENOMEM;
            return;
        }
        if (!async_mode && !replies_) {
            init_->system = UV_ENOMEM;
            return;
        }
        if (async_mode) {
            if (!async_ || !archive_async_) {
                init_->system = UV_ENOMEM;
                return;
            }
            init_.emplace(async_->status());
            if (!init_->ok())
                return;

            init_.emplace(archive_async_->status());
            if (!init_->ok())
                return;
            init_.emplace(Failure{Code::unavailable});
        }
        if (auto error = interop::start_thread<Lane, entry>(&thread_, this); error != 0) {
            init_->system = error;
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    Lane(std::string root, Key key, bool read_only)
        : Lane(transfer::move(root), transfer::move(key), read_only, false) {}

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
    [[nodiscard]] Reply read(SnapshotReadView view) noexcept {
        return dispatch([this, view] { return cell_->writer->read(view); });
    }
    [[nodiscard]] Reply read() noexcept {
        return read(SnapshotReadView::durable);
    }

    [[nodiscard]] Reply save(PackedValue value, bool rebase) noexcept {
        return dispatch(save_work(transfer::move(value), rebase));
    }
    [[nodiscard]] Reply save_history(HistoryShellValue shell, PackedValue history,
                                     bool rebase) noexcept {
        return dispatch(
            history_work(history_write(transfer::move(shell), transfer::move(history), {}, rebase),
                         false, nullptr));
    }
    [[nodiscard]] Reply save_history_metadata(HistoryShellValue shell, PackedValue history,
                                              memory_metadata::WriteQuery metadata,
                                              bool rebase) noexcept {
        return dispatch(history_work(history_write(transfer::move(shell), transfer::move(history),
                                                   transfer::move(metadata), rebase),
                                     false, nullptr));
    }
    [[nodiscard]] Reply reset(PackedValue value) noexcept {
        return dispatch(reset_work(transfer::move(value)));
    }
    [[nodiscard]] Admission submit_read(SnapshotReadView view) noexcept {
        return submit([this, view] { return cell_->writer->read(view); });
    }
    [[nodiscard]] Admission submit_read() noexcept {
        return submit_read(SnapshotReadView::durable);
    }

    [[nodiscard]] Admission submit_save(PackedValue value, bool rebase) noexcept {
        return submit(save_work(transfer::move(value), rebase));
    }
    [[nodiscard]] Admission submit_history(HistoryShellValue shell, PackedValue history,
                                           bool rebase) noexcept {
        return submit(
            history_work(history_write(transfer::move(shell), transfer::move(history), {}, rebase),
                         false, nullptr));
    }
    using InboxCommit = InboxAck;

  private:
    // The executor may start immediately after admission. Only owned inputs
    // cross the handoff. A failed preparation poisons the same FIFO as a
    // failed physical write, including the next flush or terminal barrier.
    template <class Capture>
    [[nodiscard]] Failure enqueue_round(HistoryShellValue shell, Capture capture,
                                        memory_metadata::WriteQuery metadata) noexcept {
        if (!init_->ok() || !async_ || !archive_async_ || !round_queue_)
            return {Code::unavailable};
        auto* query = std::get_if<SnapshotShellQuery>(&shell);
        if (!query || !query->identity.sequence)
            return {Code::invalid};
        if (round_queue_->failed.sent())
            return {Code::busy};
        bool const first = !round_queue_->active.sent();
        if (first) {
            round_queue_->sequence = query->identity.sequence - 1;
            round_queue_->first_error.reset();
            round_queue_->failed.reset();
            round_queue_->active.notify();
        }
        if (!round_queue_->slots.acquire()) {
            if (first)
                round_queue_->active.reset();
            return {Code::busy};
        }
        Task task{ff_static::bind_once(
            [this](HistoryShellValue envelope, Capture pending,
                   memory_metadata::WriteQuery facts) noexcept {
                if (!round_queue_->first_error) {
                    if constexpr (std::same_as<Capture, PackedValue>) {
                        (void)persist(history_write(transfer::move(envelope),
                                                    transfer::move(pending), transfer::move(facts),
                                                    false),
                                      true, nullptr);
                    } else {
                        auto bytes = pending.pack();
                        if (!bytes.failure.ok()) {
                            round_queue_->first_error.emplace(bytes.failure);
                            round_queue_->failed.notify();
                        } else
                            (void)persist(history_write(transfer::move(envelope),
                                                        PackedValue{transfer::move(bytes).value},
                                                        transfer::move(facts), false),
                                          true, nullptr);
                    }
                }
                round_queue_->slots.release();
            },
            transfer::move(shell), transfer::move(capture), transfer::move(metadata))};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            round_queue_->slots.release();
            if (first)
                round_queue_->active.reset();
            return {Code::busy};
        }
        return {};
    }

  public:
    // Admit one intermediate round capture into the storage-lane FIFO. Returns
    // busy when the bounded queue is full, faulted or closed so the caller can
    // fall back to the ordinary joined save as backpressure.
    [[nodiscard]] Failure submit_round_queued(HistoryShellValue shell, PackedValue history,
                                              memory_metadata::WriteQuery metadata) noexcept {
        return enqueue_round(transfer::move(shell), transfer::move(history),
                             transfer::move(metadata));
    }
    // A detached capture may pin sealed data but cannot call into the shape
    // image, history owner or resident on the storage lane.
    template <class Capture>
        requires requires(Capture value) {
            { value.pack() } noexcept -> std::same_as<Outcome<Bytes>>;
        }
    [[nodiscard]] Failure submit_round_capture(HistoryShellValue shell, Capture capture,
                                               memory_metadata::WriteQuery metadata) noexcept {
        return enqueue_round(transfer::move(shell), transfer::move(capture),
                             transfer::move(metadata));
    }
    // Join every previously queued round write without appending a new delta.
    // The task is ordered after them on the same single-producer FF executor.
    [[nodiscard]] Admission submit_round_flush() noexcept {
        if (!init_->ok() || !async_ || !archive_async_ || !round_queue_)
            return {{Code::unavailable}};
        if (!round_queue_->active.sent())
            return {{Code::busy}};
        return submit_round_barrier([this]() noexcept {
            return Reply{round_queue_->first_error.value_or(Failure{}), round_queue_->sequence};
        });
    }
    // Producer-side reset after the joined barrier/flush or its failed join
    // has drained every queued task; no lane task reads these fields after.
    [[nodiscard]] Failure finish_round_queue() noexcept {
        if (!round_queue_ || !round_queue_->active.sent())
            return {Code::invalid};
        if (!round_queue_->slots.idle())
            return {Code::busy};
        round_queue_->active.reset();
        round_queue_->failed.reset();
        round_queue_->first_error.reset();
        round_queue_->sequence = 0;
        return {};
    }
    [[nodiscard]] Admission submit_history_metadata(HistoryShellValue shell, PackedValue history,
                                                    memory_metadata::WriteQuery metadata,
                                                    bool rebase, InboxCommit commit) noexcept {
        const bool queued = round_queue_ && round_queue_->active.sent();
        auto work = history_work(history_write(transfer::move(shell), transfer::move(history),
                                               transfer::move(metadata), rebase),
                                 queued, commit);
        if (queued)
            return submit_round_barrier(transfer::move(work));
        return submit(transfer::move(work));
    }
    [[nodiscard]] Admission submit_reset(PackedValue value) noexcept {
        return submit(reset_work(transfer::move(value)));
    }
    [[nodiscard]] int wake_fd() const noexcept {
        return async_ && init_->ok() ? async_->fd() : -1;
    }
    [[nodiscard]] Taken take(JournalNumber ticket) noexcept {
        return async_ && init_->ok() ? async_->take(ticket) : Taken{{Code::unavailable}};
    }

  private:
    // Producers only: bind the durable ledger once, retaining no failed key
    // admission. Stage may create a pristine ledger; target/reconcile may not.
    archive_outbox::Receipt bind_archive(bool write) noexcept {
        if (archive_owner_)
            return archive_owner_->status();
        auto status = archive_owner_.emplace(archive_root_, write).status();
        if (status.code != archive_outbox::Code::ok)
            archive_owner_.reset();
        return status;
    }
    template <class F> Admission submit_archive_effect(F fn, bool mutates) noexcept {
        if (!init_->ok())
            return {*init_};
        if (round_queue_ && round_queue_->active.sent())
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
        Task task{ff_static::bind_once(
            [this, ticket](auto fn) noexcept {
                archive_async_->complete(ticket, ArchiveValue(fn()));
            },
            transfer::move(fn))};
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
        return archive_owner_->reconcile_current(transfer::move(input));
    }

  public:
    [[nodiscard]] Admission submit_archive(archive_outbox::ReconcileQuery query) noexcept {
        return submit_archive_effect(
            ff_static::bind_once(
                [this](auto input) { return reconcile_archive(transfer::move(input)); },
                transfer::move(query)),
            true);
    }
    [[nodiscard]] Admission
    submit_bound_archive(std::uint64_t sequence, archive_outbox::ReconcileQuery query,
                         std::optional<snapshot_retirement::Plan> cleanup) noexcept {
        return submit_archive_effect(
            ff_static::bind_once(
                [this,
                 sequence](archive_outbox::ReconcileQuery input,
                           std::optional<snapshot_retirement::Plan> plan) -> BoundArchiveReceipt {
                    auto guard = cell_->writer->guard_checkpoint(sequence);
                    if (!guard.failure.ok())
                        return {guard.failure};
                    auto joined = reconcile_archive(transfer::move(input));
                    auto released = guard.value.close();
                    BoundArchiveReceipt result{release_status(released), transfer::move(joined)};

                    if (plan && result.checkpoint.ok() && result.archive->complete())
                        result.cleanup.emplace(cell_->writer->settle_snapshot_retirements(
                            sequence, *transfer::move(plan)));
                    return result;
                },
                transfer::move(query), transfer::move(cleanup)),
            true);
    }

  private:
    static Failure release_status(int error) noexcept {
        return error ? Failure{Code::cleanup, error, Extent::not_applied, error} : Failure{};
    }
    // The generated phase is the sole decision authority. Keep the physical
    // observations separate, including the close result for each directory.
    ResetStorageReceipt reset_commit(ResetStorageCommand input) {
        using E = ResetCommitMachine::Event;
        ResetCommitMachine phase;
        if (!input.sequence || input.sequence == std::numeric_limits<std::uint64_t>::max() ||
            input.source.incarnation.empty() || input.successor.empty() ||
            input.source.incarnation == input.successor || input.archive.operation.empty())
            return phase.reject({.source_guard = {Code::invalid}});
        auto source = cell_->writer->guard_checkpoint(input.sequence);
        if (!source.failure.ok() || !phase.dispatch<E::Guard>())
            return phase.reject({.source_guard = source.failure,
                                 .source_release = release_status(source.value.close())});
        auto prior = reconcile_archive({std::exchange(input.source, {}), true});
        const bool verified = prior.complete() && phase.dispatch<E::Prior>();
        // Release before staging. Saving later verifies the cursor again.
        auto release = release_status(source.value.close());
        if (!verified || !release.ok())
            return phase.reject({.source_release = release, .prior = transfer::move(prior)});
        auto operation = input.archive.operation;
        auto status = bind_archive(true);
        auto staged = status.code == archive_outbox::Code::ok
                          ? archive_owner_->stage_current({std::exchange(input.archive, {}), true})
                          : status;
        if (!reset_archive_committed(staged) || !phase.dispatch<E::Stage>())
            return phase.reject({.prior = transfer::move(prior), .staged = staged});
        auto time = archive_calendar::now();
        auto targeted = time
                            ? archive_owner_->set_reset_target(
                                  {transfer::move(operation), input.successor, time->epoch_seconds})
                            : archive_outbox::Receipt{archive_outbox::Code::unavailable};
        if (!reset_archive_committed(targeted) || !phase.dispatch<E::Target>())
            return phase.reject(
                {.prior = transfer::move(prior), .staged = staged, .targeted = targeted});
        auto saved = cell_->writer->save_history(std::exchange(input.shell, {}),
                                                 std::exchange(input.history, {}), true,
                                                 std::exchange(input.metadata, {}));
        if (!saved.failure.ok() || !saved.changed || saved.sequence != input.sequence + 1 ||
            !phase.dispatch<E::Commit>())
            return phase.reject({.prior = transfer::move(prior),
                                 .staged = staged,
                                 .targeted = targeted,
                                 .saved = transfer::move(saved)});
        auto successor = cell_->writer->guard_checkpoint(saved.sequence);
        if (!successor.failure.ok())
            return phase.reject({.target_guard = successor.failure,
                                 .prior = transfer::move(prior),
                                 .staged = staged,
                                 .targeted = targeted,
                                 .saved = transfer::move(saved)});
        auto reconciled = reconcile_archive({{std::exchange(input.successor, {}), {}, {}}, true});
        auto closed = release_status(successor.value.close());
        ResetStorageReceipt result{.target_release = closed,
                                   .prior = transfer::move(prior),
                                   .reconciled = transfer::move(reconciled),
                                   .staged = staged,
                                   .targeted = targeted,
                                   .saved = transfer::move(saved)};
        if (!result.reconciled->complete() || !closed.ok() || !phase.dispatch<E::Reconcile>())
            return phase.reject(transfer::move(result));
        result.phase = phase.state();
        if (input.cleanup)
            result.cleanup.emplace(cell_->writer->settle_snapshot_retirements(
                result.saved->sequence, *transfer::move(input).cleanup));
        return result;
    }

  public:
    // One outstanding physical receipt, with staging before journal CAS.
    [[nodiscard]] Admission submit_reset_commit(ResetStorageCommand command) noexcept {
        return submit_archive_effect(
            ff_static::bind_once([this](auto input) { return reset_commit(transfer::move(input)); },
                                 transfer::move(command)),
            true);
    }
    [[nodiscard]] Admission submit_archive_stage(archive_outbox::Stage command) noexcept {
        return submit_archive_effect(ff_static::bind_once(
                                         [this](auto value) {
                                             auto status = bind_archive(true);
                                             return status.code == archive_outbox::Code::ok
                                                        ? archive_owner_->stage(
                                                              transfer::move(value))
                                                        : status;
                                         },
                                         transfer::move(command)),
                                     true);
    }
    [[nodiscard]] Admission
    submit_archive_prepared(archive_outbox::PreparedStage command) noexcept {
        return submit_archive_effect(ff_static::bind_once(
                                         [this](auto value) {
                                             auto status = bind_archive(true);
                                             return status.code == archive_outbox::Code::ok
                                                        ? archive_owner_->stage_prepared(
                                                              transfer::move(value))
                                                        : status;
                                         },
                                         transfer::move(command)),
                                     true);
    }
    [[nodiscard]] Admission submit_archive_current(archive_outbox::PreparedStage command) noexcept {
        return submit_archive_effect(ff_static::bind_once(
                                         [this](auto value) {
                                             auto status = bind_archive(true);
                                             return status.code == archive_outbox::Code::ok
                                                        ? archive_owner_->stage_current(
                                                              transfer::move(value))
                                                        : status;
                                         },
                                         transfer::move(command)),
                                     true);
    }
    [[nodiscard]] Admission submit_archive_target(archive_outbox::ResetTarget command) noexcept {
        return submit_archive_effect(
            ff_static::bind_once(
                [this](auto value) -> archive_outbox::Receipt {
                    if (!archive_owner_) {
                        auto found = archive_outbox::inventory(archive_root_);
                        if (found.receipt.code != archive_outbox::Code::ok)
                            return found.receipt;
                        if (found.names.empty())
                            return {archive_outbox::Code::missing};
                    }
                    auto status = bind_archive(false);
                    return status.code == archive_outbox::Code::ok
                               ? archive_owner_->set_reset_target(transfer::move(value))
                               : status;
                },
                transfer::move(command)),
            true);
    }
    [[nodiscard]] Admission submit_archive_inventory() noexcept {
        return submit_archive_effect([this] { return archive_outbox::inventory(archive_root_); },
                                     false);
    }
    [[nodiscard]] int archive_wake_fd() const noexcept {
        return archive_async_ && init_->ok() ? archive_async_->fd() : -1;
    }
    [[nodiscard]] ArchiveTaken take_archive(JournalNumber ticket) noexcept {
        return archive_async_ && init_->ok() ? archive_async_->take(ticket)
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
        return *init_;
    }
};
}
