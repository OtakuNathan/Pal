#pragma once
#include "../include/pal_native/storage/owner.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "local_process_io.hpp"
#include "file_backend_awaitable.hpp"
#define SM_DEF "local_process_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::local_process {
struct Phase final : jacquard::LocalProcessPhase::Machine<Phase> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Phase::validate_rulebook());
using file_commit::require;
using Payload = std::unique_ptr<Work>;
using Receipt = logical::Receipt<Payload>;

template <bool Launch> struct Operation {
    using Request = Payload;
    using Result = Payload;
    using Io = file_io::Phase;
    struct State {
        Payload task;
        Io phase{};
    };
    static void queue(State* s) noexcept {
        require(s->phase.template dispatch<Io::Event::Queue>());
    }
    static void perform(State* s) noexcept {
        require(s->phase.template dispatch<Io::Event::Start>());
        if constexpr (Launch)
            s->task->error = s->task->launch();
        else
            s->task->collect();
        require(s->phase.template dispatch<Io::Event::Finish>());
    }
    static void allocation_failed(State* s) noexcept {
        s->task->error = ENOMEM;
        require(s->phase.template dispatch<Io::Event::Finish>());
    }
    static void joined(State* s, int status) noexcept {
        if (s->phase.state() == Io::State::Queued)
            require(s->phase.template dispatch<Io::Event::Refuse>());
        if (status && !s->task->error)
            s->task->error = -status;
        require(s->phase.template dispatch<Io::Event::Join>());
    }
    static void refused(State* s, int status) noexcept {
        joined(s, status);
    }
    static void cancelled(State* s, file_cancellation::Kind) noexcept {
        // A launch already in progress can still return an owned process.
        if (s->task->pid < 0 && !s->task->error)
            s->task->error = ECANCELED;
    }
    static Result cancelled_result(file_cancellation::Kind) noexcept {
        return {};
    }
    static Result consume(State* s) noexcept {
        return std::exchange(s->task, {});
    }
};

struct Poll {
    int descriptor = -1;
    int delay_ms = -1;
    std::optional<Result> result{};
};
class ReturnPort {
    mutable lease::access::exclusive_access<Receipt> slot_;

  public:
    explicit ReturnPort(lease::access::exclusive_access<Receipt> slot) noexcept
        : slot_(transfer::move(slot)) {}
    void send(Receipt value) const noexcept {
        slot_.assign(transfer::move(value));
    }
    Receipt take() noexcept {
        return {std::exchange(slot_->code, logical::Code::indeterminate),
                std::exchange(slot_->value, {})};
    }
};

// This Portal object is pinned by the facet coroutine. Only the owner
// polls the child or signals its session group. FF workers do bounded I/O
// at launch and collection, never wait for the command to finish.
class LocalProcess {
    using S = Phase::State;
    using E = Phase::Event;
    Phase phase_;
    std::string root_;
    uv_loop_t loop_{};
    bool initialized_ = false;
    std::optional<file_cancellation::Control> launching_;
    Receipt returned_{logical::Code::indeterminate};
    ReturnPort port_{lease::access::make_rw(returned_)};
    lease::access::shared_access<ReturnPort> route_{lease::access::make_ro(port_)};
    Payload work_;
    struct Progress {
        int error = 0;
        bool started = false;
        std::optional<int> status;
        bool expired = false, cancelled = false, signalled = false;
    } facts_;
    int ready_ = -1;
    template <bool Launch> void dispatch() noexcept {
        using Op = Operation<Launch>;
        auto sink = [route = route_](Receipt receipt) { route->send(transfer::move(receipt)); };
        file_backend::start<Op>(&loop_, std::exchange(work_, {}),
                                file_backend::Receiver<Op, decltype(sink)>{transfer::move(sink)},
                                Launch ? *launching_ : file_cancellation::Control{});
    }
    Poll finish(int error) noexcept {
        if (error && !facts_.error)
            facts_.error = error;
        if (phase_.state() == S::Collecting)
            require(phase_.dispatch<E::Deliver>());
        else
            require(phase_.dispatch<E::Refuse>());
        auto captures = work_ && work_->collected ? *std::exchange(work_->collected, std::nullopt)
                                                  : Work::Capture{};
        work_.reset();
        return {-1, -1,
                Result{facts_.error, facts_.started, facts_.status, facts_.expired,
                       facts_.cancelled, facts_.signalled, std::exchange(captures.out, {}),
                       transfer::move(captures).err}};
    }
    int collect_status() noexcept {
        int status = 0;
        pid_t code;
        do
            code = ::waitpid(work_->pid, &status, WNOHANG);
        while (code < 0 && errno == EINTR);
        if (!code)
            return 0;
        if (code < 0)
            facts_.error = errno;
        else if (WIFEXITED(status))
            facts_.status.emplace(WEXITSTATUS(status));
        else if (WIFSIGNALED(status))
            facts_.status.emplace(-WTERMSIG(status));
        else
            return 0;
        work_->pid = -1;
        if (ready_ >= 0)
            ::close(std::exchange(ready_, -1));
        require(phase_.dispatch<E::Reap>());
        dispatch<false>();
        return 1;
    }

  public:
    explicit LocalProcess(std::string root) noexcept : root_(transfer::move(root)) {}
    LocalProcess(LocalProcess const&) = delete;
    ~LocalProcess() {
        if (!initialized_)
            return;
        // Interpreter abandonment only. The work payload reaps an unclaimed
        // child after its FF callback has physically returned.
        if (phase_.state() == S::Launching && launching_)
            (*launching_)->cancel();
        if (uv_loop_alive(&loop_))
            uv_run(&loop_, UV_RUN_DEFAULT);
        if (ready_ >= 0)
            ::close(ready_);
        require(uv_loop_close(&loop_) == 0);
    }
    unsigned start(Input input) noexcept {
        if (phase_.state() != S::Ready)
            return EALREADY;
        input.root.assign(std::exchange(root_, {}));
        auto invalid = [](std::string_view s) { return s.find(char{}) != std::string::npos; };
        int code = 0;
        if (input.argv.empty() || input.argv.front().empty() || input.root.empty() ||
            input.root.front() != '/' || invalid(input.root) || invalid(input.cwd) ||
            std::any_of(input.argv.begin(), input.argv.end(), invalid) || !input.timeout ||
            input.timeout > 600000)
            code = EINVAL;
        else if (!launching_.emplace(file_cancellation::make()))
            code = ENOMEM;
        else if (auto rc = uv_loop_init(&loop_))
            code = -rc;
        else {
            initialized_ = true;
            work_.reset(storage::try_owner<Work>(transfer::move(input)).release());
            if (!work_)
                code = ENOMEM;
        }
        if (code) {
            require(phase_.dispatch<E::Refuse>());
            return static_cast<unsigned>(code);
        }
        require(phase_.dispatch<E::Submit>());
        dispatch<true>();
        return 0;
    }
    Poll poll(unsigned cancel) noexcept {
        if (phase_.state() == S::Ready || phase_.state() == S::Settled) {
            Result refused;
            refused.error = EINVAL;
            return {-1, -1, transfer::move(refused)};
        }
        if (cancel && !facts_.expired && !facts_.cancelled) {
            facts_.cancelled = true;
            if (phase_.state() == S::Launching)
                (*launching_)->cancel();
        }
        for (;;) {
            if (phase_.state() == S::Launching || phase_.state() == S::Collecting) {
                if (uv_run(&loop_, UV_RUN_NOWAIT))
                    return {uv_backend_fd(&loop_), -1};
                auto reply = port_.take();
                if (reply.code != logical::Code::ok || !reply.value)
                    return finish(facts_.cancelled ? ECANCELED : ENOMEM);
                work_.reset(reply.value.release());
                if (phase_.state() == S::Collecting)
                    return finish(work_->error);
                if (work_->pid <= 0)
                    return finish(work_->error ? work_->error : EIO);
                require(phase_.dispatch<E::Spawn>());
                facts_.started = true;
                facts_.error = work_->error;
#if defined(__linux__) && defined(SYS_pidfd_open)
                ready_ = static_cast<int>(::syscall(SYS_pidfd_open, work_->pid, 0));
#endif
            }
            if (collect_status())
                continue;
            auto remaining =
                std::chrono::ceil<std::chrono::milliseconds>(*work_->deadline - Clock::now())
                    .count();
            if (phase_.state() == S::Running &&
                (facts_.cancelled || remaining <= 0 || facts_.error)) {
                facts_.expired = !facts_.cancelled && remaining <= 0;
                require(phase_.dispatch<E::Stop>());
                if (!::kill(-work_->pid, SIGKILL))
                    facts_.signalled = true;
                else if (errno != ESRCH)
                    facts_.error = errno;
                continue;
            }
            int delay = phase_.state() == S::Running ? static_cast<int>(remaining) : -1;
            if (ready_ < 0)
                delay = delay < 0 ? 5 : std::min(delay, 5);
            return {ready_, delay};
        }
    }
};
}
