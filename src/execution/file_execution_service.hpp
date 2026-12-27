#pragma once
#include "file_execution.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
namespace pal::native_v1::execution::file_execution {
namespace ff = flux_foundry;
// These are scoped owner calls, not escaped data loans. The ABI route is
// pinned before enqueue and released only after every work/poll callback joins.
struct Services {
    Host life;
    uv_loop_t* loop;
    ff::uv_executor* executor;
    logical::Code (*status)(void*) noexcept;
    bool (*pin)(void*) noexcept;
    bool (*pin_reply)(void*) noexcept;
    void (*release_reply)(void*) noexcept;
    std::optional<Work> (*next)(void*, Dispatcher&) noexcept;
    void (*progress)(void*, Dispatcher&, Ticket) noexcept;
    void (*feedback)(void*, Dispatcher&, Ticket) noexcept;
    void (*stop)(void*, Dispatcher&) noexcept;
    logical::Code (*read_check)(void*, file_read::Request const&);
    logical::Receipt<file_read::Authorization> (*read_authorize)(void*, file_read::Source const&);
    logical::Status (*read_publish)(void*, file_read::Result const&);
    logical::Status (*mutation_authorize)(void*, file_mutation::Context&);
    logical::Status (*mutation_admit)(void*, file_mutation::Context&);
    logical::Status (*mutation_publish)(void*, file_mutation::Context&);
    logical::Receipt<file_mutation::Prepared> (*helper_hold)(void*, file_mutation::Result,
                                                             file_cancellation::Control);
    void (*retain)(void*, file_mutation::Context const&, bool) noexcept;
};
class Service final {
    Services host_;
    Slots slots_;
    OwnerCell<Dispatcher> owner_;
    bool pumping_ = false;
    void run(Work work) noexcept {
        auto host = host_;
        auto task = work.task;
        if (auto* read = std::get_if<file_read::Request>(&work.request)) {
            auto check = [host](file_read::Request const* request) {
                return host.read_check(host.life.route, *request);
            };
            auto authorize = [host](file_read::Source const* source) {
                return host.read_authorize(host.life.route, *source);
            };
            auto publish = [host](file_read::Result const* result) {
                return host.read_publish(host.life.route, *result);
            };
            auto sink = [this, task](logical::Receipt<file_read::Result> result) noexcept {
                complete(task, {result.code, file_registry::Error::none, std::move(result.value)});
            };
            file_read::start(host.loop, std::move(*read), std::move(check), std::move(authorize),
                             std::move(publish), std::move(sink), std::move(work.control));
            return;
        }
        auto request = std::move(std::get<file_mutation::Request>(work.request));
        auto authorize = [host](file_mutation::Context* value) {
            return host.mutation_authorize(host.life.route, *value);
        };
        auto admit = [host](file_mutation::Context* value) {
            return host.mutation_admit(host.life.route, *value);
        };
        if (work.helper) {
            auto prepared = [this, host, task, control = work.control](
                                logical::Receipt<file_mutation::Result> result) mutable noexcept {
                if (result.code != logical::Code::ok) {
                    complete(task, {result.code});
                    return;
                }
                auto held = host.helper_hold(host.life.route, std::move(result.value), control);
                owner_.write([&](Dispatcher& value) { value.offer_helper(task, std::move(held)); });
                progress(task);
                pump();
            };
            file_mutation::prepare(host.loop, std::move(request), std::move(authorize),
                                   std::move(admit), std::move(prepared), std::move(work.control));
        } else {
            auto publish = [host](file_mutation::Context* value) {
                return host.mutation_publish(host.life.route, *value);
            };
            auto sink = [this, host,
                         task](logical::Receipt<file_mutation::Result> result) noexcept {
                if (result.value.context)
                    host.retain(host.life.route, *result.value.context, false);
                complete(task, {result.code, file_registry::Error::none, std::move(result.value)});
            };
            file_mutation::start(host.loop, std::move(request), std::move(authorize),
                                 std::move(admit), std::move(publish), std::move(sink),
                                 std::move(work.control));
        }
    }
    void complete(Ticket task, Output result) noexcept {
        owner_.write([&](Dispatcher& value) { value.complete(task, std::move(result)); });
        progress(task);
        pump();
    }

  public:
    explicit Service(Services host) : host_(host), owner_(&slots_) {}
    Service(Service const&) = delete;
    std::size_t pending() const noexcept {
        return slots_.outstanding();
    }
    Submission submit(Request request) noexcept {
        auto code = host_.status(host_.life.route);
        if (code != logical::Code::ok)
            return {code};
        if (request.kind > 3)
            return {logical::Code::invalid};
        if (!host_.pin(host_.life.route))
            return {logical::Code::closed};
        auto ticket = request.kind == 2 ? slots_.reserve(work_capacity, work_capacity + 1)
                                        : slots_.reserve(0, work_capacity);
        if (!ticket) {
            host_.life.release(host_.life.route);
            return {logical::Code::full};
        }
        auto refuse = [&](logical::Code result) noexcept {
            require(slots_.refuse(*ticket));
            host_.life.release(host_.life.route);
            return Submission{result};
        };
        if (request.notice_fd > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
            return refuse(logical::Code::invalid);
#ifdef F_DUPFD_CLOEXEC
        int fd = ::fcntl(static_cast<int>(request.notice_fd), F_DUPFD_CLOEXEC, 0);
#else
        int fd = ::dup(static_cast<int>(request.notice_fd));
#endif
        if (fd < 0)
            return refuse(logical::Code::unavailable);
        auto flags = ::fcntl(fd, F_GETFL, 0);
        if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
            ::close(fd);
            return refuse(logical::Code::unavailable);
        }
        auto control = (request.kind == 0 || request.kind == 3) ? file_cancellation::make()
                                                                : file_cancellation::Control{};
        if ((request.kind == 0 || request.kind == 3) && !control) {
            ::close(fd);
            return refuse(logical::Code::allocation_failed);
        }
        std::unique_ptr<Dispatcher::Node> node(new (std::nothrow) Dispatcher::Node(
            std::move(request), *ticket, std::move(control), host_.life, fd));
        if (!node) {
            ::close(fd);
            return refuse(logical::Code::allocation_failed);
        }
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        try {
#endif
            ff::uv_executor::task_t task([this, node = std::move(node)]() mutable noexcept {
                auto ticket = node->task;
                owner_.write(
                    [&](Dispatcher& value) { value.enqueue(host_.loop, std::move(node)); });
                progress(ticket);
                pump();
            });
            if (host_.executor->try_dispatch_batch(&task, 1) != 1)
                return refuse(logical::Code::full);
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        } catch (...) {
            return refuse(logical::Code::allocation_failed);
        }
#endif
        return {logical::Code::ok, *ticket};
    }
    logical::Receipt<Output> take(Ticket task) noexcept {
        if (!host_.pin_reply(host_.life.route))
            return {logical::Code::closed};
        struct Pin {
            Services host;
            ~Pin() {
                host.release_reply(host.life.route);
            }
        } pin{host_};
        auto value = slots_.take(task);
        if (!value)
            return {logical::Code::stale};
        // One admitted progress message per successful, stamped payload take.
        ff::uv_executor::task_t notify([this, task]() noexcept {
            progress(task);
            pump();
        });
        require(host_.executor->try_dispatch_batch(&notify, 1) == 1);
        return {logical::Code::ok, std::move(*value)};
    }
    logical::Status feedback(Feedback input) noexcept {
        if (input.kind > 3 || input.helper_kind > 4)
            return {logical::Code::invalid};
        if (!host_.pin_reply(host_.life.route))
            return {logical::Code::closed};
        struct Pin {
            Services host;
            ~Pin() {
                host.release_reply(host.life.route);
            }
        } pin{host_};
        auto ticket = input.task;
        if (!slots_.send(ticket, std::move(input)))
            return {logical::Code::stale};
        ff::uv_executor::task_t notify([this, ticket]() noexcept {
            owner_.write(
                [&](Dispatcher& value) { host_.feedback(host_.life.route, value, ticket); });
            progress(ticket);
            pump();
        });
        require(host_.executor->try_dispatch_batch(&notify, 1) == 1);
        return {logical::Code::ok, true};
    }
    bool uses_store(logical::StoreNumber store) const noexcept {
        return owner_.read([&](Dispatcher const& value) { return value.uses_store(store); });
    }
    bool cancel(file_registry::Cancel const& request) noexcept {
        return owner_.write([&](Dispatcher& value) { return value.cancel(request); });
    }
    void progress(Ticket task) noexcept {
        owner_.write([&](Dispatcher& value) {
            // A physical helper receipt already accepted from its caller must be
            // recorded before EOF withdraws that caller's presentation interest.
            host_.feedback(host_.life.route, value, task);
            host_.progress(host_.life.route, value, task);
        });
    }
    void pump() noexcept {
        if (pumping_)
            return;
        pumping_ = true;
        // Starts are bounded by admitted credits. Inline FF refusals cannot recurse into
        // an owner loan; completions leave work for this same bounded pump.
        for (std::size_t i = 0; i < Dispatcher::capacity; ++i) {
            auto work = owner_.write(
                [&](Dispatcher& value) { return host_.next(host_.life.route, value); });
            if (!work)
                break;
            run(std::move(*work));
        }
        pumping_ = false;
    }
    void stop() noexcept {
        owner_.write([&](Dispatcher& value) { host_.stop(host_.life.route, value); });
    }
};
}
