#pragma once
#include "pal_native/bind_once.hpp"
#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
#include "memory_swap_status_reader.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../include/pal_native/thread_affinity.hpp"
#include "../include/pal_native/storage/owner.hpp"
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
    port::Owner<index_refresh::Operation> operation;
    std::optional<SwapStatusQuery> swap;
};
// One native storage producer. All SQLite work, including FTS/inventory
// traversal, happens off the resident's libuv lane. It receives an owning
// scoped root descriptor, never a pointer to the host or configuration.
class Lane final {
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    const ThreadAffinity consumer_{};
    // Only the queue crosses the producer/consumer boundary. Replies share
    // one stable endpoint, including a detached completion during shutdown.
    using Queue = p::TypedAsyncTransport<Outcome>;
    class Producer final {
        Queue* const queue_;

      public:
        explicit Producer(Queue* queue) noexcept : queue_(queue) {}
        Producer(Producer const&) = delete;
        void complete(p::JournalNumber ticket, Outcome value) const noexcept {
            queue_->complete(ticket, transfer::move(value));
        }
    };
    using Port = lease::access::shared_access<Producer const, lease::access::shared>;
    Queue queue_;
    Producer const producer_{&queue_};
    Port replies_ = lease::access::make_ro<lease::access::shared>(producer_);
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    p::Failure init_{p::Code::unavailable};
    int producer_cleanup_ = 0;
    bool started_ = false;
    bool on_consumer() const noexcept {
        return consumer_.here();
    }
    static void entry(Lane* self) noexcept {
        self->run();
    }
    struct Completion final {
        Port port;
        p::JournalNumber ticket;
        p::Descriptor directory;
        index_refresh::Binding binding;
        Completion(decltype(port) sink, p::JournalNumber t, p::Descriptor dir,
                   index_refresh::Binding target) noexcept
            : port(transfer::move(sink)), ticket(t), directory(transfer::move(dir)),
              binding(transfer::move(target)) {}
        void finish(index_refresh::Delivery delivery) noexcept {
            // Release the image effect before publishing its owned receipt.
            auto receipt = index_refresh::settle(transfer::move(delivery));
            if (receipt.code == index_refresh::Code::completed) {
                auto state = providers(binding.root, directory.take());
                auto* selected = std::get_if<ProviderSnapshot>(&state);
                if (receipt.provider != binding.provider || !receipt.diagnostic.empty() ||
                    !selected || selected->generation != binding.generation ||
                    selected->provider != binding.provider)
                    return port->complete(
                        ticket, index_refresh::Receipt{
                                    index_refresh::Code::unconfirmed,
                                    {},
                                    {},
                                    "Native index refresh provider binding or receipt changed"});
            }
            port->complete(ticket, Outcome{transfer::move(receipt)});
        }
    };
    static bool matches(const InspectionJob* job, const index_refresh::Binding* binding) noexcept {
        if (binding->root != job->root ||
            (job->refresh->provider && *job->refresh->provider != binding->provider))
            return false;
        auto selected =
            providers(job->root, p::Descriptor(posix::duplicate_cloexec(job->directory.get(), 0)));
        auto* roster = std::get_if<ProviderSnapshot>(&selected);
        return roster && roster->provider == binding->provider &&
               roster->generation == binding->generation;
    }
    // The operation's dispatch table belongs to the optional image. Retire it on
    // this worker before starting the detached transport or posting a result.
    struct Refresh final {
        port::Owner<index_refresh::Operation> operation;
        std::variant<port::Owner<index_refresh::Dispatch>, index_refresh::Receipt>
        start(index_refresh::Request request) {
            if (auto dispatch = operation->detach(request))
                return dispatch;
            return operation->invoke(transfer::move(request));
        }
    };
    void execute(p::JournalNumber ticket, InspectionJob* job) noexcept {
        if (job->kind == InspectionKind::refresh) {
            auto binding = job->operation->binding();
            if (!matches(job, &binding)) {
                job->operation.reset();
                return replies_->complete(
                    ticket,
                    index_refresh::Receipt{index_refresh::Code::refused,
                                           {},
                                           {},
                                           "Memory index refresh provider generation changed."});
            }
            job->refresh->provider.emplace(binding.provider);
            auto reply = port::create<index_refresh::Reply, Completion>(
                replies_, ticket, job->directory.take(), transfer::move(binding));
            if (!reply) {
                job->operation.reset();
                return replies_->complete(
                    ticket,
                    index_refresh::Receipt{index_refresh::Code::refused,
                                           {},
                                           {},
                                           "Memory index refresh completion allocation failed."});
            }
            auto request = *std::exchange(job->refresh, {});
            auto result = Refresh{std::exchange(job->operation, {})}.start(transfer::move(request));
            if (auto* dispatch = std::get_if<port::Owner<index_refresh::Dispatch>>(&result))
                return (*dispatch)->start(&loop_, transfer::move(reply));
            return reply->finish(std::get<index_refresh::Receipt>(transfer::move(result)));
        }
        auto root = std::exchange(job->root, {});
        auto directory = job->directory.take();
        if (job->kind == InspectionKind::swap_status)
            return replies_->complete(ticket,
                                      swap_status(transfer::move(root), transfer::move(directory),
                                                  *std::exchange(job->swap, {})));
        // Recovery can briefly hold the catalogue at startup. Match the
        // swap-status read budget here on the inspection worker only.
        if (job->kind == InspectionKind::providers)
            return replies_->complete(
                ticket, providers(transfer::move(root), transfer::move(directory), 250));
        replies_->complete(ticket, inspect(transfer::move(root), transfer::move(directory),
                                           std::exchange(job->configuration, {})));
    }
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
        init_.code = p::Code::ok;
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        producer_cleanup_ = uv_loop_close(&loop_);
    }
    p::Failure stop_producer() noexcept {
        if (started_) {
            if (executor_)
                executor_->close();
            if (auto error = uv_thread_join(&thread_); error != 0) {
                stdio::line(stderr, {"native L3 inventory FF thread join failed (",
                                     std::to_string(error), ")"});
                std::terminate();
            }
            started_ = false;
            init_.code = p::Code::unavailable;
        }
        return producer_cleanup_ ? p::Failure{p::Code::cleanup, producer_cleanup_} : p::Failure{};
    }

  public:
    Lane() {
        if (auto status = queue_.status(); !status.ok()) {
            lease::access::make_rw(init_).assign(status);
            return;
        }
        if (auto error = interop::start_thread<Lane, entry>(&thread_, this); error != 0) {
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
        queue_.after_producer_join();
    }
    [[nodiscard]] p::Failure status() const noexcept {
        return init_;
    }
    [[nodiscard]] int wake_fd() const noexcept {
        return queue_.fd();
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
        auto admission = queue_.preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        // The executor joins before this lane can retire. Only the job and
        // ticket travel to the worker; dispatch uses the producer's own loop.
        Task task{ff_static::bind_once(
            [this, ticket](InspectionJob item) noexcept { execute(ticket, &item); },
            transfer::move(job))};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{p::Code::busy}};
        if (!queue_.admit(ticket))
            std::terminate();
        return admission;
    }
    [[nodiscard]] p::TypedTaken<Outcome> take(p::JournalNumber ticket) noexcept {
        return queue_.take(ticket);
    }
    [[nodiscard]] InspectionFailure failed_wait(p::JournalNumber ticket, int system,
                                                bool mutating) noexcept {
        if (!on_consumer())
            return {{p::Code::unavailable}};
        auto observed = queue_.take(ticket);
        if (!observed.transport.ok() && !observed.ready) {
            if (mutating)
                observed.transport.extent = p::Extent::unknown;
            return {observed.transport};
        }
        auto cleanup = stop_producer();
        auto taken = observed.ready ? transfer::move(observed) : queue_.take(ticket);
        auto closed = queue_.close();
        return {{p::Code::io, system, mutating ? p::Extent::unknown : p::Extent::not_applied,
                 !cleanup.ok()  ? cleanup.system
                 : !closed.ok() ? closed.system
                                : taken.transport.system},
                taken.ready ? std::optional<Outcome>(transfer::move(taken).reply) : std::nullopt};
    }
    [[nodiscard]] InspectionFailure failed_wait(p::JournalNumber ticket, int system) noexcept {
        return failed_wait(transfer::move(ticket), system, false);
    }

    [[nodiscard]] p::Failure close() noexcept {
        if (!on_consumer())
            return {p::Code::unavailable};
        auto idle = queue_.can_close();
        if (!idle.ok())
            return idle;
        auto joined = stop_producer();
        auto closed = queue_.close();
        return joined.ok() ? closed : joined;
    }
};
}
