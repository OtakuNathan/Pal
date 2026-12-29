#pragma once
#include "../include/pal_native/stdio_line.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
#include "../include/pal_native/transfer.hpp"
#include "read_values.hpp"
#include "pal_native/thread_affinity.hpp"
#include "../execution/owner_cell.hpp"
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
    struct OpenReadOnly {
        std::string path;
    };
    struct Startup {
        StorageReply storage;
        ArchiveTimezoneRead timezone{{StorageCode::unavailable}, {}};
    };
    struct Reader {
        ResidentIdentityOwner owner;
        Startup apply(OpenReadOnly open) {
            auto storage = owner.configure(transfer::move(open).path, Access::read_only);
            if (!storage)
                return {transfer::move(storage)};
            // Detach the cold archive policy on the SQLite owner thread.
            return {transfer::move(storage), owner.archive_timezone()};
        }
        ServiceReply apply(ReadOperation operation) {
            switch (operation) {
            case ReadOperation::inspect:
                return owner.apply(ReadProjection{});
            case ReadOperation::refresh:
                return owner.apply(RefreshIdentity{});
            case ReadOperation::prompt:
                return owner.apply(RefreshPrompt{});
            }
            return {{StorageCode::invalid}};
        }
    };
    using Cell = execution::OwnerCell<Reader>;
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    const ThreadAffinity consumer_{};
    std::string path_;
    persistence::TypedAsyncTransport<ServiceReply> receipts_;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    std::optional<Cell> owner_;
    std::optional<persistence::Failure> init_{persistence::Failure{persistence::Code::unavailable}};
    std::optional<Startup> startup_;
    int producer_cleanup_ = 0;
    bool started_ = false;

    bool on_consumer() const noexcept {
        return consumer_.here();
    }
    static void entry(ReadLane* self) noexcept {
        self->run();
    }
    void run() noexcept {
        owner_.emplace();
        startup_.emplace(owner_->apply(OpenReadOnly{std::exchange(path_, {})}));
        if (!startup_->storage) {
            owner_.reset();
            ready_.release();
            return;
        }
        if (auto error = uv_loop_init(&loop_); error != 0) {
            init_->system = error;
            owner_.reset();
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 32, 16);
        if (executor_->error() != 0) {
            init_->system = executor_->error();
            executor_.reset();
            producer_cleanup_ = uv_loop_close(&loop_);
            owner_.reset();
            ready_.release();
            return;
        }
        init_.emplace();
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
                stdio::line(stderr, {"native identity FF thread join failed (",
                                     std::to_string(error), ")"});
                std::terminate();
            }
            started_ = false;
            init_.emplace(persistence::Failure{persistence::Code::unavailable});
        }
        return producer_cleanup_
                   ? persistence::Failure{persistence::Code::cleanup, producer_cleanup_}
                   : persistence::Failure{};
    }

  public:
    explicit ReadLane(std::string path) : path_(transfer::move(path)) {
        if (auto status = receipts_.status(); !status.ok()) {
            init_.emplace(status);
            return;
        }
        if (auto error = interop::start_thread<ReadLane, entry>(&thread_, this); error != 0) {
            init_->system = error;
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
        return *init_;
    }
    [[nodiscard]] StorageReply storage_status() const {
        return startup_ ? startup_->storage : StorageReply{StorageCode::unavailable};
    }
    [[nodiscard]] ArchiveTimezoneRead archive_timezone() const {
        return on_consumer() && startup_ ? startup_->timezone
                                         : ArchiveTimezoneRead{{StorageCode::unavailable}, {}};
    }
    [[nodiscard]] int wake_fd() const noexcept {
        return receipts_.fd();
    }
    [[nodiscard]] persistence::Admission submit(ReadOperation operation) noexcept {
        if (!on_consumer())
            return {{persistence::Code::unavailable}};
        if (!init_->ok())
            return {*init_};
        auto admission = receipts_.preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket, operation]() noexcept {
            receipts_.complete(ticket, owner_->apply(operation));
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
        auto first = receipts_.take(ticket);
        if (!first.transport.ok() && !first.ready)
            return {first.transport};
        auto cleanup = stop_producer();
        auto take = first.ready ? transfer::move(first) : receipts_.take(ticket);
        auto closed = receipts_.close();
        return {{persistence::Code::io, system, persistence::Extent::not_applied,
                 !cleanup.ok()  ? cleanup.system
                 : !closed.ok() ? closed.system
                                : take.transport.system},
                take.ready ? std::optional<StorageReply>(transfer::move(take).reply.storage)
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
