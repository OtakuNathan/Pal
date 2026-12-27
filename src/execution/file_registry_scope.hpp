#pragma once
#include "lifecycle_gate.hpp"
#include "logical_state.hpp"
#include "file_cancellation.hpp"
#include "../detail/blocking_replies.hpp"
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#include <flux_foundry/executor/uv_executor.h>
#else
#include <flow/flow.h>
#include <executor/uv_executor.h>
#endif
#include <atomic>
#include <limits>
#include <optional>

namespace pal::native_v1::execution::file_scope {
namespace ff = flux_foundry;
using Code = logical::Code;
struct FlowFailure {};
struct Host {
    void* route;
    bool (*stopped)(void*) noexcept;
    void (*poison)(void*) noexcept;
};
struct Grant {
    Code code = Code::invalid;
};
class Boundary;
struct Seed {
    Boundary* route;
    GateTicketNumber ticket;
    Host host;
    Code code = Code::invalid;
};
using Result = ff::result_t<Seed, FlowFailure>;
struct Awaitable final : ff::awaitable_base<Awaitable, Seed, FlowFailure> {
    using async_result_type = Result;
    static constexpr bool support_cancel = false;
    Seed seed;
    explicit Awaitable(Result&& input) noexcept : seed(std::move(input).value()) {}
    bool available() const noexcept {
        return true;
    }
    void cancel() noexcept {
        std::terminate();
    }
    int submit() noexcept;
    void complete(Code code) noexcept {
        seed.code = code;
        resume(Result(ff::value_tag, std::move(seed)));
        release();
    }
};
// An FF resume route, never an access capability for gate or file data. The
// awaitable retains its controller until this one-shot notice is consumed.
class Notice final : public GrantNotice {
    Awaitable* route_;
    bool delivered_ = false;

  public:
    explicit Notice(Awaitable* route) noexcept : route_(route) {}
    ~Notice() override;
    bool deliver(GateCode code) noexcept override;
};

class Boundary final {
    using Replies = detail::BlockingReplies<32, 128>;
    struct State {
        // A separate stable allocation has its own authority lineage. An inline
        // first member aliases State's address and cannot be a second Lease root.
        std::unique_ptr<RegistryAuthority> registry = std::make_unique<RegistryAuthority>();
        lease::access::exclusive_access<RegistryAuthority> registry_access{
            lease::access::make_rw(*registry)};
        GateAuthority gate;
        explicit State(unsigned capacity) : gate(capacity) {}
    };
    Replies entries_, releases_;
    OwnerCell<State> state_;
    std::atomic<std::uint64_t> next_{1};
    std::atomic<Code> health_{Code::ok}; // Inspection only; failed entry poisons the owning lane.
    struct Frame {
        Boundary* owner;
        Frame* previous = nullptr;
        file_cancellation::Control control{};
        void const* host = nullptr;
    };
    // Scoped ABI reentrancy detection only; no business data is borrowed here.
    inline static thread_local Frame* current_ = nullptr;
    static void require(bool value) noexcept {
        if (!value)
            std::terminate();
    }
    struct Receiver {
        using value_type = Result;
        Boundary* owner;
        Replies::Ticket ticket;
        void emplace(Result&& result) noexcept {
            owner->entries_.complete(ticket,
                                     Grant{result.has_error() ? Code::allocation_failed
                                                              : std::move(result).value().code});
        }
    };
    inline static constinit ff::flow_impl::inline_executor inline_resume_{};
    static constexpr auto blueprint() noexcept {
        return ff::make_blueprint<Seed, FlowFailure>() | ff::via(&inline_resume_) |
               ff::await<Awaitable>(&inline_resume_) | ff::end();
    }
    GateTicketNumber next_ticket() noexcept {
        auto value = next_.load(std::memory_order_relaxed);
        while (value &&
               !next_.compare_exchange_weak(
                   value, value == std::numeric_limits<std::uint64_t>::max() ? 0 : value + 1,
                   std::memory_order_relaxed)) {
        }
        return {value};
    }

  public:
    // The parent holds a physical caller pin for the entire Permit lifetime.
    // Release has its own pre-reserved slot and prebuilt FF task, so waiting
    // admissions and ordinary logical calls cannot consume its progress credit.
    class Permit final {
        Boundary* owner_;
        ff::uv_executor* executor_;
        GateTicketNumber number_;
        Replies::Ticket receipt_;
        std::optional<ff::uv_executor::task_t> release_;
        Frame frame_;
        bool held_ = false;
        friend class Boundary;
        Permit(Boundary* owner, ff::uv_executor* executor, GateTicketNumber number,
               Replies::Ticket receipt, void const* host) noexcept
            : owner_(owner), executor_(executor), number_(number), receipt_(receipt),
              frame_{owner, nullptr, {}, host} {}
        bool prepare() {
            frame_.control = file_cancellation::make();
            if (!frame_.control)
                return false;
            release_.emplace([owner = owner_, number = number_, receipt = receipt_]() noexcept {
                auto code = owner->state_.write([number](State& state) noexcept {
                    return state.gate.release(state.registry_access.borrow_ro(), number);
                });
                owner->releases_.complete(receipt, code);
            });
            return true;
        }
        void claimed() noexcept {
            held_ = true;
            frame_.previous = current_;
            current_ = &frame_;
        }

      public:
        Permit(Permit const&) = delete;
        ~Permit() {
            if (!held_) {
                owner_->releases_.refuse(receipt_);
                return;
            }
            require(current_ == &frame_);
            current_ = frame_.previous;
            require(executor_->try_dispatch_batch(&*release_, 1) == 1);
            require(owner_->releases_.template take<GateCode>(receipt_) == GateCode::ok);
        }
    };
    struct Access {
        Code code;
        std::unique_ptr<Permit> permit{};
    };
    explicit Boundary(unsigned capacity)
        : entries_(capacity), releases_(capacity), state_(capacity) {}
    ~Boundary() {
        require(empty());
    }
    explicit operator bool() const noexcept {
        return bool(entries_) && bool(releases_);
    }
    bool inside() const noexcept {
        for (auto* frame = current_; frame; frame = frame->previous)
            if (frame->owner == this)
                return true;
        return false;
    }
    static file_cancellation::Control controller(void const* host) noexcept {
        // Caller-thread scope lookup only; never dereference a closing lane's
        // optional Boundary just to discover that this caller has no permit.
        for (auto* frame = current_; frame; frame = frame->previous)
            if (frame->host == host)
                return frame->control;
        return {};
    }
    Code health() const noexcept {
        return health_.load(std::memory_order_acquire);
    }
    void fault(Host host) noexcept {
        health_.store(Code::indeterminate, std::memory_order_release);
        host.poison(host.route);
    }
    GateSnapshot snapshot() const noexcept {
        return state_.read([](State const& state) noexcept { return state.gate.snapshot(); });
    }
    bool empty() const noexcept {
        return state_.read([](State const& state) noexcept { return state.gate.size() == 0; });
    }
    void stop() noexcept {
        state_.write([](State& state) noexcept {
            (void)state.gate.shutdown();
            state.gate.publish_refusals();
        });
    }
    void enter(Seed seed, std::unique_ptr<Notice> notice) noexcept {
        if (health() != Code::ok || seed.host.stopped(seed.host.route)) {
            (void)notice->deliver(GateCode::closed);
            return;
        }
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        try {
#endif
            state_.write([seed, notice = std::move(notice)](State& state) mutable {
                require(state.gate.request(state.registry_access.borrow_ro(), seed.ticket,
                                           GateMode::exclusive, std::move(notice)) == GateCode::ok);
            });
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        } catch (...) {
            fault(seed.host);
            stop();
        }
#endif
    }
    Access acquire(ff::uv_executor* executor, Host host) noexcept {
        if (inside())
            return {Code::invalid};
        if (health() != Code::ok)
            return {health()};
        auto entry = entries_.try_reserve();
        if (!entry)
            return {Code::full};
        auto release = releases_.try_reserve();
        if (!release) {
            entries_.refuse(*entry);
            return {Code::full};
        }
        auto number = next_ticket();
        if (!number.value) {
            entries_.refuse(*entry);
            releases_.refuse(*release);
            return {Code::overflow};
        }
        std::unique_ptr<Permit> permit;
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        try {
#endif
            permit.reset(new (std::nothrow) Permit(this, executor, number, *release, host.route));
            if (!permit) {
                entries_.refuse(*entry);
                releases_.refuse(*release);
                return {Code::allocation_failed};
            }
            if (!permit->prepare()) {
                entries_.refuse(*entry);
                return {Code::allocation_failed};
            }
            ff::uv_executor::task_t start([this, number, host, ticket = *entry]() noexcept {
                // This starts on the real FF owner. The explicit inline via/await
                // keeps both grant and refusal on that same lane; Python runs only
                // after the synchronous ABI caller consumes its receipt.
                static constexpr auto plan = blueprint();
                auto receiver = Receiver{this, ticket};
                auto runner = ff::make_runner_view(plan, receiver);
                if (!runner(Seed{this, number, host}))
                    receiver.emplace(ff::error_t<FlowFailure>{FlowFailure{}});
            });
            if (executor->try_dispatch_batch(&start, 1) != 1) {
                entries_.refuse(*entry);
                return {Code::full};
            }
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
        } catch (...) {
            entries_.refuse(*entry);
            if (!permit)
                releases_.refuse(*release);
            return {Code::allocation_failed};
        }
#endif
        auto result = entries_.template take<Grant>(*entry);
        if (result.code != Code::ok)
            return {result.code};
        permit->claimed();
        return {Code::ok, std::move(permit)};
    }
};
inline bool Notice::deliver(GateCode code) noexcept {
    if (delivered_)
        std::terminate();
    delivered_ = true;
    route_->complete(code == GateCode::ok                       ? Code::ok
                     : route_->seed.route->health() == Code::ok ? Code::closed
                                                                : Code::indeterminate);
    return true;
}
inline Notice::~Notice() {
    if (!delivered_) {
        // A failed node insertion can destroy the notice while the actor loan
        // is unwinding. Publish poison before the failure receipt, then let the
        // enclosing enter() catch drain other tickets after that loan returns.
        route_->seed.route->fault(route_->seed.host);
        route_->complete(Code::indeterminate);
    }
}
inline int Awaitable::submit() noexcept {
    retain();
    std::unique_ptr<Notice> notice;
    notice.reset(new (std::nothrow) Notice(this));
    if (!notice) {
        complete(Code::allocation_failed);
        return 0;
    }
    seed.route->enter(seed, std::move(notice));
    return 0;
}
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::execution::file_scope::FlowFailure> {
    static pal::native_v1::execution::file_scope::FlowFailure make() noexcept {
        return {};
    }
};
template <>
struct async_submission_failed_error<pal::native_v1::execution::file_scope::FlowFailure> {
    static pal::native_v1::execution::file_scope::FlowFailure make(int) noexcept {
        return {};
    }
};
template <> struct cancel_error<pal::native_v1::execution::file_scope::FlowFailure> {
    static pal::native_v1::execution::file_scope::FlowFailure make(cancel_kind) noexcept {
        return {};
    }
};
}
