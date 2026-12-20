#pragma once
#include "../config/plugin_service.hpp"
#include <uv.h>
#include <cstdio>
#include <csignal>
#include <functional>
#include <memory>
#include <new>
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
    Join join;
    static void dispose(uv_handle_t* handle) noexcept {
        delete static_cast<Process*>(reinterpret_cast<uv_process_t*>(handle));
    }
    static void exited(uv_process_t* handle, std::int64_t status, int signal) noexcept {
        auto* self = static_cast<Process*>(handle);
        auto notify = std::exchange(self->join, {});
        auto id = self->generation;
        if (notify)
            notify({id, status, signal});
        else
            uv_close(reinterpret_cast<uv_handle_t*>(handle), dispose);
    }
};
struct Timer : uv_timer_t {
    Number generation;
    Wake wake;
    static void dispose(uv_handle_t* handle) noexcept {
        delete static_cast<Timer*>(reinterpret_cast<uv_timer_t*>(handle));
    }
    static void fired(uv_timer_t* handle) noexcept {
        auto* self = static_cast<Timer*>(handle);
        auto notify = std::exchange(self->wake, {});
        auto id = self->generation;
        notify(id);
    }
};
// Ownership passes to the libuv close callback only on retirement. A normal
// exit is joined by exited(), and timer delivery by retry(), on this loop.
class Child final {
    struct Release {
        void operator()(Process* process) const noexcept {
            if (!process->join) {
                uv_close(reinterpret_cast<uv_handle_t*>(static_cast<uv_process_t*>(process)),
                         Process::dispose);
                return;
            }
            // Last-resort cleanup when the owner is abandoned before graceful join.
            // Keep the watcher until the exact child has been reaped.
            process->join = {};
            int error = uv_process_kill(process, SIGKILL);
            if (error && error != UV_ESRCH)
                std::fprintf(stderr, "plugin child cleanup failed (%d)\n", error);
        }
        void operator()(Timer* timer) const noexcept {
            timer->wake = {};
            uv_close(reinterpret_cast<uv_handle_t*>(static_cast<uv_timer_t*>(timer)),
                     Timer::dispose);
        }
    };
    std::unique_ptr<Process, Release> process_;
    std::unique_ptr<Timer, Release> timer_;
    service::Lifetime lifetime_;
    using Step = service::Step;
    static bool valid(std::string const& text) noexcept {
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
    [[nodiscard]] int terminate(Number generation, int signal = SIGTERM) noexcept {
        if (!process_ || !process_->join || process_->generation != generation ||
            lifetime_.state() != service::S::Stopping)
            return UV_EINVAL;
        return uv_process_kill(process_.get(), signal);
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
        auto timer = std::unique_ptr<Timer>(new (std::nothrow) Timer{});
        if (!timer)
            return UV_ENOMEM;
        if (auto rc = uv_timer_init(loop, timer.get()))
            return rc;
        timer->generation = step.generation;
        timer->wake = std::move(wake);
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
        for (auto& arg : spec.arguments) {
            if (!valid(arg))
                return UV_EINVAL;
            args.push_back(arg.data());
        }
        args.push_back(nullptr);
        for (auto& item : spec.environment) {
            if (!valid(item) || item.empty() || item.front() == '=' ||
                item.find('=') == std::string::npos)
                return UV_EINVAL;
            env.push_back(item.data());
        }
        env.push_back(nullptr);
        auto process = std::unique_ptr<Process>(new (std::nothrow) Process{});
        if (!process)
            return UV_ENOMEM;
        process->generation = step.generation;
        process->join = std::move(join);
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
                stdio[fd].flags = UV_INHERIT_FD;
                stdio[fd].data.fd = fd;
            }
        }
        if (spec.private_fd >= 0) {
            stdio[3].flags = UV_INHERIT_FD;
            stdio[3].data.fd = spec.private_fd;
            options.stdio_count = 4;
        }
        if (spec.peer_fd >= 0) {
            if (spec.private_fd < 0 || spec.private_fd == spec.peer_fd)
                return UV_EINVAL;
            stdio[4].flags = UV_INHERIT_FD;
            stdio[4].data.fd = spec.peer_fd;
            options.stdio_count = 5;
        }
        if (spec.assignment_fd != -1) {
            if (spec.assignment_fd < 3 || spec.peer_fd < 0 || spec.assignment_fd == spec.peer_fd ||
                spec.assignment_fd == spec.private_fd)
                return UV_EINVAL;
            stdio[5].flags = UV_INHERIT_FD;
            stdio[5].data.fd = spec.assignment_fd;
            options.stdio_count = 6;
        }
        if (int rc = uv_spawn(loop, process.get(), &options)) {
            process->join = {};
            uv_close(reinterpret_cast<uv_handle_t*>(static_cast<uv_process_t*>(process.release())),
                     Process::dispose);
            return rc;
        }
        process_.reset(process.release());
        return 0;
    }
};
}
