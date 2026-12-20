#pragma once
#include "memory_swap_status_reader.hpp"
#include "../persistence/async_slot.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <semaphore>
#include <lease/lease.hpp>

namespace pal::native_v1::memory::l3_inventory {
enum class InspectionKind { inventory, providers, refresh, swap_status };
struct InspectionJob {
    std::string root;
    p::Descriptor directory;
    config::RuntimeConfig configuration;
    InspectionKind kind = InspectionKind::inventory;
    std::optional<index_refresh::Request> refresh;
    std::unique_ptr<index_refresh::Operation> operation;
    std::optional<SwapStatusQuery> swap;
};
// One native storage producer. All SQLite work, including FTS/inventory
// traversal, happens off the resident's libuv lane. It receives an owning
// scoped root descriptor, never a pointer to the host or configuration.
class Lane final {
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    const std::thread::id consumer_ = std::this_thread::get_id();
    p::TypedAsyncTransport<Outcome> receipts_;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    p::Failure init_{p::Code::unavailable};
    int producer_cleanup_ = 0;
    bool started_ = false;
    bool on_consumer() const noexcept {
        return consumer_ == std::this_thread::get_id();
    }
    static void entry(void* raw) noexcept {
        static_cast<Lane*>(raw)->run();
    }
    struct Completion final : index_refresh::Reply {
        lease::access::exclusive_access<p::TypedAsyncTransport<Outcome>> port;
        p::JournalNumber ticket;
        p::Descriptor directory;
        index_refresh::Binding binding;
        Completion(decltype(port) sink, p::JournalNumber t, p::Descriptor dir,
                   index_refresh::Binding target) noexcept
            : port(std::move(sink)), ticket(t), directory(std::move(dir)),
              binding(std::move(target)) {}
        void finish(index_refresh::Receipt receipt) noexcept override {
            if (receipt.code == index_refresh::Code::completed) {
                auto state = providers(binding.root, std::move(directory));
                auto* selected = std::get_if<ProviderSnapshot>(&state);
                if (receipt.provider != binding.provider || !receipt.diagnostic.empty() ||
                    !selected || selected->generation != binding.generation ||
                    selected->provider != binding.provider)
                    receipt = {index_refresh::Code::unconfirmed,
                               {},
                               {},
                               "Native index refresh provider binding or receipt changed"};
            }
            port->complete(ticket, Outcome{std::move(receipt)});
        }
    };
    void run() noexcept {
        if (auto error = uv_loop_init(&loop_)) {
            init_.system = error;
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 32, 16);
        if (executor_->error() != 0) {
            init_.system = executor_->error();
            executor_.reset();
            producer_cleanup_ = uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        init_ = {};
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        producer_cleanup_ = uv_loop_close(&loop_);
    }
    p::Failure stop_producer() noexcept {
        if (started_) {
            if (executor_)
                executor_->close();
            if (auto error = uv_thread_join(&thread_); error != 0) {
                std::fprintf(stderr, "native L3 inventory FF thread join failed (%d)\n", error);
                std::terminate();
            }
            started_ = false;
            init_ = {p::Code::unavailable};
        }
        return producer_cleanup_ ? p::Failure{p::Code::cleanup, producer_cleanup_} : p::Failure{};
    }

  public:
    Lane() {
        if (auto status = receipts_.status(); !status.ok()) {
            init_ = status;
            return;
        }
        if (auto error = uv_thread_create(&thread_, entry, this); error != 0) {
            init_.system = error;
            return;
        }
        started_ = true;
        // Only the cold owner construction waits for executor initialization.
        ready_.acquire();
    }
    Lane(Lane const&) = delete;
    Lane& operator=(Lane const&) = delete;
    ~Lane() {
        if (!stop_producer().ok())
            std::fputs("native L3 inventory FF loop join failed\n", stderr);
        receipts_.after_producer_join();
    }
    [[nodiscard]] p::Failure status() const noexcept {
        return init_;
    }
    [[nodiscard]] int wake_fd() const noexcept {
        return receipts_.fd();
    }
    [[nodiscard]] p::Admission submit(InspectionJob job) noexcept {
        if (!on_consumer())
            return {{p::Code::unavailable}};
        if (!init_.ok())
            return {init_};
        if (job.root.empty() || !job.directory.valid() ||
            (job.kind == InspectionKind::refresh && (!job.refresh || !job.operation)) ||
            (job.kind == InspectionKind::swap_status) != bool(job.swap))
            return {{p::Code::invalid}};
        auto admission = receipts_.preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket, job = std::move(job)]() mutable noexcept {
            Outcome value;
            if (job.kind == InspectionKind::refresh) {
                auto binding = job.operation->binding();
                auto observed = [&] {
                    auto selected = providers(
                        job.root, p::Descriptor(::fcntl(job.directory.get(), F_DUPFD_CLOEXEC, 0)));
                    auto* roster = std::get_if<ProviderSnapshot>(&selected);
                    return roster && roster->provider == binding.provider &&
                           roster->generation == binding.generation;
                };
                if (binding.root != job.root ||
                    (job.refresh->provider && *job.refresh->provider != binding.provider) ||
                    !observed())
                    value =
                        index_refresh::Receipt{index_refresh::Code::refused,
                                               {},
                                               {},
                                               "Memory index refresh provider generation changed."};
                else {
                    job.refresh->provider = binding.provider;
                    auto reply =
                        std::make_unique<Completion>(lease::access::make_rw(receipts_), ticket,
                                                     std::move(job.directory), std::move(binding));
                    if (auto dispatch = job.operation->detach(*job.refresh)) {
                        job.operation.reset();
                        return dispatch->start(loop_, std::move(reply));
                    }
                    auto receipt = job.operation->invoke(std::move(*job.refresh));
                    job.operation.reset();
                    return reply->finish(std::move(receipt));
                }
                // The provider operation's vtable belongs to the optional image.
                // Retire it on this worker before publishing the joined receipt.
                job.operation.reset();
            } else if (job.kind == InspectionKind::swap_status)
                value = swap_status(std::move(job.root), std::move(job.directory),
                                    std::move(*job.swap));
            else if (job.kind == InspectionKind::providers) {
                // Recovery can briefly hold the catalogue at startup. Match the
                // swap-status read budget here on the inspection worker only.
                value = providers(std::move(job.root), std::move(job.directory), 250);
            } else
                value = inspect(std::move(job.root), std::move(job.directory),
                                std::move(job.configuration));
            receipts_.complete(ticket, std::move(value));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{p::Code::busy}};
        if (!receipts_.admit(ticket))
            std::terminate();
        return admission;
    }
    [[nodiscard]] p::TypedTaken<Outcome> take(p::JournalNumber ticket) noexcept {
        return receipts_.take(ticket);
    }
    [[nodiscard]] InspectionFailure failed_wait(p::JournalNumber ticket, int system,
                                                bool mutating = false) noexcept {
        if (!on_consumer())
            return {{p::Code::unavailable}};
        auto taken = receipts_.take(ticket);
        if (!taken.transport.ok() && !taken.ready) {
            if (mutating)
                taken.transport.extent = p::Extent::unknown;
            return {taken.transport};
        }
        auto cleanup = stop_producer();
        if (!taken.ready)
            taken = receipts_.take(ticket);
        auto closed = receipts_.close();
        return {{p::Code::io, system, mutating ? p::Extent::unknown : p::Extent::not_applied,
                 !cleanup.ok()  ? cleanup.system
                 : !closed.ok() ? closed.system
                                : taken.transport.system},
                taken.ready ? std::optional<Outcome>(std::move(taken.reply)) : std::nullopt};
    }
    [[nodiscard]] p::Failure close() noexcept {
        if (!on_consumer())
            return {p::Code::unavailable};
        auto idle = receipts_.can_close();
        if (!idle.ok())
            return idle;
        auto joined = stop_producer();
        auto closed = receipts_.close();
        return joined.ok() ? closed : joined;
    }
};
}
