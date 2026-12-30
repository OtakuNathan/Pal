#pragma once
#include "../include/pal_native/stdio_line.hpp"
#include "pal_native/interop/posix/process/child.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../config/plugin_service.hpp"
#include <uv.h>
#include <cstdio>
#include <csignal>
#include <functional>
#include <memory>
#include <optional>
#include "pal_native/storage/owner.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include <string_view>
#include <string>
#include <vector>
#include <utility>

namespace pal::native_v1::bootstrap::plugin_child {
namespace service = config::plugin_service;
using service::Number;
struct Launch {
    std::string image;
    std::vector<std::string> arguments, environment;
    int private_fd{-1};
    bool session_leader{false};
    int peer_fd{-1};
    // Process-scoped capability supplied by the assignment supervisor only.
    int assignment_fd{-1};
};
struct Exit {
    Number generation;
    std::int64_t status;
    int signal;
};
using Join = std::function<void(Exit)>;
using Wake = std::function<void(Number)>;
struct Process : uv_process_t {
    Number generation;
    std::optional<Join> join;
    Process(Number id, Join callback) noexcept
        : uv_process_t{}, generation(id), join(transfer::move(callback)) {}
    static void dispose(uv_handle_t* handle) noexcept {
        std::unique_ptr<Process> reclaim(static_cast<Process*>(uv_handle_get_data(handle)));
    }
    void retire() noexcept {
        auto* handle = interop::uv_handle(static_cast<uv_process_t*>(this));
        uv_handle_set_data(handle, this);
        uv_close(handle, dispose);
    }
    static void exited(uv_process_t* handle, std::int64_t status, int signal) noexcept {
        auto* self = static_cast<Process*>(handle);
        auto notify = std::exchange(self->join, {});
        auto id = self->generation;
        if (notify)
            (*notify)({id, status, signal});
        else
            self->retire();
    }
};
struct Timer : uv_timer_t {
    Number generation;
    std::optional<Wake> wake;
    Timer(Number id, Wake callback) noexcept
        : uv_timer_t{}, generation(id), wake(transfer::move(callback)) {}
    static void dispose(uv_handle_t* handle) noexcept {
        std::unique_ptr<Timer> reclaim(static_cast<Timer*>(uv_handle_get_data(handle)));
    }
    void retire() noexcept {
        auto* handle = interop::uv_handle(static_cast<uv_timer_t*>(this));
        uv_handle_set_data(handle, this);
        uv_close(handle, dispose);
    }
    static void fired(uv_timer_t* handle) noexcept {
        auto* self = static_cast<Timer*>(handle);
        auto notify = std::exchange(self->wake, {});
        auto id = self->generation;
        (*notify)(id);
    }
};
// Ownership passes to the libuv close callback only on retirement. A normal
// exit is joined by exited(), and timer delivery by retry(), on this loop.
class Child final {
    struct Release {
        void operator()(Process* process) const noexcept {
            if (!process->join) {
                process->retire();
                return;
            }
            // Last-resort cleanup when the owner is abandoned before graceful join.
            // Keep the watcher until the exact child has been reaped.
            process->join.reset();
            int error = uv_process_kill(process, SIGKILL);
            if (error && error != UV_ESRCH)
                stdio::line(stderr, {"plugin child cleanup failed (", std::to_string(error), ")"});
        }
        void operator()(Timer* timer) const noexcept {
            timer->wake.reset();
            timer->retire();
        }
    };
    std::unique_ptr<Process, Release> process_;
    std::unique_ptr<Timer, Release> timer_;
    service::Lifetime lifetime_;
    using Step = service::Step;
    static bool valid(std::string_view text) noexcept {
        return text.find('\0') == std::string::npos;
    }

  public:
    Child() = default;
    Child(Child const&) = delete;
    Child& operator=(Child const&) = delete;
    int pid() const noexcept {
        return process_ && process_->join ? process_->pid : 0;
    }
    auto state() const noexcept {
        return lifetime_.state();
    }
    bool admits(Number generation) const noexcept {
        return lifetime_.admits(generation);
    }
    Number generation() const noexcept {
        return lifetime_.generation();
    }
    [[nodiscard]] Step launch() noexcept {
        return lifetime_.launch();
    }
    [[nodiscard]] Step authenticate(Number generation, Number now) noexcept {
        if (!process_ || !process_->join)
            return {service::Code::illegal};
        return lifetime_.authenticated(generation, now);
    }
    [[nodiscard]] Step stop(Number generation) noexcept {
        auto step = lifetime_.stop(generation);
        if (step.action == service::Action::detached)
            timer_.reset();
        return step;
    }
    [[nodiscard]] int terminate(Number generation, int signal) noexcept {
        if (!process_ || !process_->join || process_->generation != generation ||
            lifetime_.state() != service::S::Stopping)
            return UV_EINVAL;
        return uv_process_kill(process_.get(), signal);
    }
    [[nodiscard]] int terminate(Number generation) noexcept {
        return terminate(generation, SIGTERM);
    }
    // A broken authenticated connection is an unexpected exit. Do not
    // manufacture a Stop event or erase its recovery history.
    [[nodiscard]] int disconnect(Number generation) noexcept {
        if (!process_ || !process_->join || process_->generation != generation ||
            !admits(generation))
            return UV_EINVAL;
        return uv_process_kill(process_.get(), SIGKILL);
    }
    [[nodiscard]] Step exited(Number generation, Number now) noexcept {
        if (generation != lifetime_.generation())
            return {service::Code::stale};
        if (process_ && process_->join)
            return {service::Code::illegal};
        process_.reset();
        return lifetime_.exited(generation, now);
    }
    [[nodiscard]] Step retry(Number generation, Number now) noexcept {
        if (generation != lifetime_.generation())
            return {service::Code::stale};
        if (timer_ && timer_->wake)
            return {service::Code::illegal};
        timer_.reset();
        return lifetime_.retry(generation, now);
    }
    [[nodiscard]] Step timer_error(Number generation) noexcept {
        if (timer_)
            return {service::Code::illegal};
        return lifetime_.timer_error(generation);
    }
    [[nodiscard]] int delay(uv_loop_t* loop, Step step, Wake wake) noexcept {
        if (!loop || !wake || timer_ || process_ || step.action != service::Action::delay ||
            step.generation != generation() || state() != service::S::Waiting)
            return UV_EINVAL;
        auto timer = storage::try_owner<Timer>(step.generation, transfer::move(wake));
        if (!timer)
            return UV_ENOMEM;
        if (auto rc = uv_timer_init(loop, timer.get()))
            return rc;
        timer_.reset(timer.release());
        int rc = uv_timer_start(timer_.get(), Timer::fired, step.delay_ms, 0);
        if (rc)
            timer_.reset();
        return rc;
    }
    [[nodiscard]] int spawn(uv_loop_t* loop, Step step, Launch spec, Join join) noexcept {
        if (!loop || !join || timer_ || process_ || step.action != service::Action::spawn ||
            step.generation != generation() || state() != service::S::Starting ||
            spec.image.empty() || spec.image.front() != '/' || !valid(spec.image) ||
            spec.private_fd < -1)
            return UV_EINVAL;
        std::vector<char*> args{spec.image.data()}, env;
        for (auto arg = spec.arguments.begin(); arg != spec.arguments.end(); ++arg) {
            if (!valid(*arg))
                return UV_EINVAL;
            args.push_back(arg->data());
        }
        args.push_back(nullptr);
        for (auto item = spec.environment.begin(); item != spec.environment.end(); ++item) {
            if (!valid(*item) || item->empty() || item->front() == '=' ||
                item->find('=') == std::string::npos)
                return UV_EINVAL;
            env.push_back(item->data());
        }
        env.push_back(nullptr);
        auto process = storage::try_owner<Process>(step.generation, transfer::move(join));
        if (!process)
            return UV_ENOMEM;
        uv_process_options_t options{};
        options.file = spec.image.c_str();
        options.args = args.data();
        options.env = env.data();
        options.exit_cb = Process::exited;
        if (spec.session_leader)
            options.flags = UV_PROCESS_DETACHED;
        uv_stdio_container_t stdio[6]{};
        options.stdio_count = 3;
        options.stdio = stdio;
        if (spec.session_leader) {
            for (int fd : {1, 2}) {
                if (fd == 1 && spec.private_fd >= 0)
                    continue;
                interop::inherit_descriptor(&stdio[fd], fd);
            }
        }
        if (spec.private_fd >= 0) {
            interop::inherit_descriptor(&stdio[3], spec.private_fd);
            options.stdio_count = 4;
        }
        if (spec.peer_fd >= 0) {
            if (spec.private_fd < 0 || spec.private_fd == spec.peer_fd)
                return UV_EINVAL;
            interop::inherit_descriptor(&stdio[4], spec.peer_fd);
            options.stdio_count = 5;
        }
        if (spec.assignment_fd != -1) {
            if (spec.assignment_fd < 3 || spec.peer_fd < 0 || spec.assignment_fd == spec.peer_fd ||
                spec.assignment_fd == spec.private_fd)
                return UV_EINVAL;
            interop::inherit_descriptor(&stdio[5], spec.assignment_fd);
            options.stdio_count = 6;
        }
        if (int rc = uv_spawn(loop, process.get(), &options)) {
            process->join.reset();
            process.release()->retire();
            return rc;
        }
        process_.reset(process.release());
        return 0;
    }
};
}
