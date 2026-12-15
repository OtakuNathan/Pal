#pragma once
#include "read_values.hpp"
#include "../persistence/async_slot.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <semaphore>

namespace pal::native_v1::identity {
// The independent resident has no identity write authority. One native FF
// producer owns the read-only repository and its published projection.
class ReadLane final {
    using Cell = execution::OwnerCell<ResidentIdentityOwner>;
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    const std::thread::id consumer_ = std::this_thread::get_id();
    std::optional<std::string> path_;
    persistence::TypedAsyncTransport<ServiceReply> receipts_;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    std::unique_ptr<Cell> owner_;
    persistence::Failure init_{persistence::Code::unavailable};
    StorageReply storage_{StorageCode::unavailable};
    ArchiveTimezoneRead archive_timezone_{{StorageCode::unavailable}, {}};
    int producer_cleanup_ = 0;
    bool started_ = false;

    bool on_consumer() const noexcept {
        return consumer_ == std::this_thread::get_id();
    }
    static void entry(void* raw) noexcept {
        static_cast<ReadLane*>(raw)->run();
    }
    void run() noexcept {
        owner_ = std::make_unique<Cell>();
        storage_ = owner_->write([path = std::move(*path_)](ResidentIdentityOwner& owner) mutable {
            return owner.configure(std::move(path), Access::read_only);
        });
        path_.reset();
        if (!storage_) {
            owner_.reset();
            ready_.release();
            return;
        }
        // Capture once on the actual SQLite owner thread. The initialization
        // receipt publishes this detached policy independently of prompt reads.
        archive_timezone_ =
            owner_->write([](ResidentIdentityOwner& owner) { return owner.archive_timezone(); });
        if (auto error = uv_loop_init(&loop_); error != 0) {
            init_.system = error;
            owner_.reset();
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 32, 16);
        if (executor_->error() != 0) {
            init_.system = executor_->error();
            executor_.reset();
            producer_cleanup_ = uv_loop_close(&loop_);
            owner_.reset();
            ready_.release();
            return;
        }
        init_ = {};
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        owner_.reset();
        producer_cleanup_ = uv_loop_close(&loop_);
    }
    persistence::Failure stop_producer() noexcept {
        if (started_) {
            if (executor_)
                executor_->close();
            if (auto error = uv_thread_join(&thread_); error != 0) {
                std::fprintf(stderr, "native identity FF thread join failed (%d)\n", error);
                std::terminate();
            }
            started_ = false;
            init_ = {persistence::Code::unavailable};
        }
        return producer_cleanup_
                   ? persistence::Failure{persistence::Code::cleanup, producer_cleanup_}
                   : persistence::Failure{};
    }

  public:
    explicit ReadLane(std::string path) : path_(std::move(path)) {
        if (auto status = receipts_.status(); !status.ok()) {
            init_ = status;
            return;
        }
        if (auto error = uv_thread_create(&thread_, entry, this); error != 0) {
            init_.system = error;
            return;
        }
        started_ = true;
        // Cold creation only; steady-state operations use the exact receipt fd.
        ready_.acquire();
    }
    ReadLane(ReadLane const&) = delete;
    ReadLane& operator=(ReadLane const&) = delete;
    ~ReadLane() {
        if (!stop_producer().ok())
            std::fputs("native identity FF loop join failed\n", stderr);
        receipts_.after_producer_join();
    }
    [[nodiscard]] persistence::Failure status() const noexcept {
        return init_;
    }
    [[nodiscard]] StorageReply storage_status() const {
        return storage_;
    }
    [[nodiscard]] ArchiveTimezoneRead archive_timezone() const {
        return on_consumer() ? archive_timezone_
                             : ArchiveTimezoneRead{{StorageCode::unavailable}, {}};
    }
    [[nodiscard]] int wake_fd() const noexcept {
        return receipts_.fd();
    }
    [[nodiscard]] persistence::Admission submit(ReadOperation operation) noexcept {
        if (!on_consumer())
            return {{persistence::Code::unavailable}};
        if (!init_.ok())
            return {init_};
        auto admission = receipts_.preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket, operation]() mutable noexcept {
            auto value = owner_->write([operation](ResidentIdentityOwner& owner) -> ServiceReply {
                switch (operation) {
                case ReadOperation::inspect:
                    return owner.apply(ReadProjection{});
                case ReadOperation::refresh:
                    return owner.apply(RefreshIdentity{});
                case ReadOperation::prompt:
                    return owner.apply(RefreshPrompt{});
                }
                return {{StorageCode::invalid}};
            });
            receipts_.complete(ticket, std::move(value));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{persistence::Code::busy}};
        if (!receipts_.admit(ticket))
            std::terminate();
        return admission;
    }
    [[nodiscard]] persistence::TypedTaken<ServiceReply>
    take(persistence::JournalNumber ticket) noexcept {
        return receipts_.take(ticket);
    }
    // A failed event-loop watch is an explicit cold failure join. The
    // producer is physically stopped before taking its exact result; no
    // retry or replacement projection may be admitted on this lane.
    [[nodiscard]] ReadFailure failed_wait(persistence::JournalNumber ticket, int system) noexcept {
        if (!on_consumer())
            return {{persistence::Code::unavailable}};
        // Refuse a stale target before touching the actual producer.
        auto take = receipts_.take(ticket);
        if (!take.transport.ok() && !take.ready)
            return {take.transport};
        auto cleanup = stop_producer();
        if (!take.ready)
            take = receipts_.take(ticket);
        auto closed = receipts_.close();
        return {{persistence::Code::io, system, persistence::Extent::not_applied,
                 !cleanup.ok()  ? cleanup.system
                 : !closed.ok() ? closed.system
                                : take.transport.system},
                take.ready ? std::optional<StorageReply>(std::move(take.reply.storage))
                           : std::nullopt};
    }
    [[nodiscard]] persistence::Failure close() noexcept {
        if (!on_consumer())
            return {persistence::Code::unavailable};
        auto idle = receipts_.can_close();
        if (!idle.ok())
            return idle;
        auto joined = stop_producer();
        auto closed = receipts_.close();
        return joined.ok() ? closed : joined;
    }
};
}
