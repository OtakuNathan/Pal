#pragma once
#include "secret_port.hpp"
#include "pal_native/static_flow.hpp"
#include <uv.h>
#include <chrono>
#include <deque>
#include <functional>
#include <limits>
#define SM_DEF "secret_file_lane_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::security {
inline std::uint64_t secret_now() noexcept {
    auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
    return seconds > 0 ? std::uint64_t(seconds) : 0;
}
class SecretFileState {
    struct Held {
        SecretNumber id;
        SecretRef ref;
        SecretFileTransaction transaction;
    };
    std::string root_;
    SecretKeys keys_;
    std::optional<Held> held_;
    std::uint64_t next_ = 1;

  public:
    SecretFileState(std::string root, SecretKeys keys)
        : root_(std::move(root)), keys_(std::move(keys)) {}
    SecretReply apply(SecretCommand command) {
        auto key = lease::access::make_ro(static_cast<SecretKeys const&>(keys_));
        if (auto* acquire = std::get_if<AcquireSecret>(&command)) {
            if (held_)
                return StoreFailure{StoreCode::busy};
            if (next_ == std::numeric_limits<std::uint64_t>::max())
                return StoreFailure{StoreCode::limit};
            auto begun = SecretFileTransaction::begin(root_, key, secret_now());
            if (auto* failure = std::get_if<StoreFailure>(&begun))
                return *failure;
            auto transaction = std::move(std::get<SecretFileTransaction>(begun));
            auto value = transaction.get(acquire->ref, key);
            if (auto* failure = std::get_if<StoreFailure>(&value))
                return *failure;
            SecretNumber id{next_++};
            held_.emplace(Held{id, std::move(acquire->ref), std::move(transaction)});
            return SecretAcquired{id, std::move(std::get<std::string>(value))};
        }
        if (auto* commit = std::get_if<CommitSecret>(&command)) {
            fernet::Cleansed value(std::move(commit->value));
            if (!held_ || held_->id.value != commit->id.value)
                return StoreFailure{StoreCode::invalid};
            auto held = std::move(*held_);
            held_.reset();
            auto failed =
                SecretFileTransaction::set(std::move(held.transaction), std::move(held.ref),
                                           std::move(value.value), key, secret_now());
            if (failed)
                return *failed;
            return SecretCommitted{commit->id};
        }
        auto id = std::get<ReleaseSecret>(command).id;
        if (!held_ || held_->id.value != id.value)
            return StoreFailure{StoreCode::invalid};
        held_.reset();
        return SecretReleased{id};
    }
    void abandon() noexcept {
        held_.reset();
    }
};
using FileWriter = lease::access::exclusive_access<SecretFileState, lease::access::shared>;
struct FileJob {
    uv_loop_t* loop;
    FileWriter owner;
    SecretCommand command;
};
struct FileFlowError {
    int system = 0;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::security::FileFlowError> {
    static auto make() noexcept {
        return pal::native_v1::security::FileFlowError{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::security::FileFlowError> {
    static auto make(int status) noexcept {
        return pal::native_v1::security::FileFlowError{status};
    }
};
template <> struct cancel_error<pal::native_v1::security::FileFlowError> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::security::FileFlowError{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::security {
class SecretFileAwaitable final
    : public flux_foundry::fast_awaitable_base<SecretFileAwaitable, SecretReply, FileFlowError> {
    std::optional<FileJob> job_;
    std::optional<SecretReply> result_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<SecretFileAwaitable*>(request->data);
        self->result_.emplace(self->job_->owner.write([self](SecretFileState& owner) {
            return owner.apply(std::move(self->job_->command));
        }));
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<SecretFileAwaitable*>(request->data);
        // Destroy the sole cross-thread write authority before publishing the
        // physical join. The model loop may reacquire it in the callback.
        self->job_.reset();
        if (self->result_)
            self->resume(async_result_type(flux_foundry::value_tag, std::move(*self->result_)));
        else
            self->resume(async_result_type(flux_foundry::error_tag,
                                           FileFlowError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<SecretReply, FileFlowError>;
    explicit SecretFileAwaitable(flux_foundry::result_t<FileJob, FileFlowError>&& input) noexcept {
        if (input.has_value())
            job_.emplace(std::move(input.value()));
    }
    bool available() const noexcept {
        return bool(job_);
    }
    int submit() noexcept {
        work_.data = this;
        int status = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
        if (status) {
            job_.reset();
            resume(async_result_type(flux_foundry::error_tag, FileFlowError{status}));
        }
        return 0;
    }
};
struct DelayPlan {
    uv_loop_t* loop;
    std::uint32_t milliseconds;
};
class SecretDelayAwaitable final
    : public flux_foundry::fast_awaitable_base<SecretDelayAwaitable, bool, FileFlowError> {
    std::optional<DelayPlan> plan_;
    uv_timer_t timer_{};
    int status_ = 0;
    static void closed(uv_handle_t* handle) noexcept {
        auto* owner = static_cast<SecretDelayAwaitable*>(handle->data);
        if (owner->status_)
            owner->resume(
                async_result_type(flux_foundry::error_tag, FileFlowError{owner->status_}));
        else
            owner->resume(async_result_type(flux_foundry::value_tag, true));
    }
    static void fired(uv_timer_t* timer) noexcept {
        uv_timer_stop(timer);
        uv_close(reinterpret_cast<uv_handle_t*>(timer), closed);
    }

  public:
    using async_result_type = flux_foundry::result_t<bool, FileFlowError>;
    explicit SecretDelayAwaitable(
        flux_foundry::result_t<DelayPlan, FileFlowError>&& input) noexcept {
        if (input.has_value())
            plan_ = std::move(input.value());
    }
    bool available() const noexcept {
        return bool(plan_);
    }
    int submit() noexcept {
        status_ = plan_->loop ? uv_timer_init(plan_->loop, &timer_) : UV_EINVAL;
        if (status_) {
            resume(async_result_type(flux_foundry::error_tag, FileFlowError{status_}));
            return 0;
        }
        timer_.data = this;
        status_ = uv_timer_start(&timer_, fired, plan_->milliseconds, 0);
        if (status_)
            uv_close(reinterpret_cast<uv_handle_t*>(&timer_), closed);
        return 0;
    }
};
struct SecretFileMachine final : jacquard::SecretFileLanePhase::Machine<SecretFileMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, SecretFileMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(SecretFileMachine::validate_rulebook());

class HostSecretPort final : public SecretIo, public std::enable_shared_from_this<HostSecretPort> {
    using State = SecretFileMachine::State;
    using Event = SecretFileMachine::Event;
    using Done = std::function<void(SecretReply)>;
    struct Pending {
        SecretCommand command;
        Done done;
    };
    SecretFileMachine phase_;
    uv_loop_t* loop_;
    std::unique_ptr<SecretFileState> state_;
    std::size_t capacity_;
    std::deque<Pending> pending_;
    std::optional<Done> in_flight_;
    SecretNumber held_{};
    std::optional<AcquireSecret> acquisition_;
    std::chrono::steady_clock::time_point deadline_{};
    static constexpr auto delay_flow = flux_foundry::make_blueprint<DelayPlan, FileFlowError>() |
                                       ff_static::await_inline<SecretDelayAwaitable>() |
                                       flux_foundry::end();
    static constexpr auto blueprint = flux_foundry::make_blueprint<FileJob, FileFlowError>() |
                                      ff_static::await_inline<SecretFileAwaitable>() |
                                      flux_foundry::end();
    template <Event E> void advance() noexcept {
        if (!phase_.template dispatch<E>()) {
            std::fputs("native secret file state invariant\n", stderr);
            std::terminate();
        }
    }
    struct Receiver {
        using value_type = flux_foundry::result_t<SecretReply, FileFlowError>;
        std::shared_ptr<HostSecretPort> owner;
        void emplace(value_type&& reply) noexcept {
            owner->settle(std::move(reply));
        }
    };
    struct DelayReceiver {
        using value_type = flux_foundry::result_t<bool, FileFlowError>;
        std::shared_ptr<HostSecretPort> owner;
        void emplace(value_type&& reply) noexcept {
            owner->retry(std::move(reply));
        }
    };
    void issue_file(SecretCommand command) {
        auto runner = flux_foundry::make_fast_runner_view(blueprint, Receiver{shared_from_this()});
        runner(FileJob{loop_, lease::access::make_rw<lease::access::shared>(*state_),
                       std::move(command)});
    }
    void retry(flux_foundry::result_t<bool, FileFlowError> reply) noexcept {
        if (!reply.has_value()) {
            advance<Event::WaitFailed>();
            complete(StoreFailure{StoreCode::unavailable, reply.error().system});
            return;
        }
        advance<Event::Retry>();
        issue_file(*acquisition_);
    }
    void start(Pending pending) {
        auto kind = phase_.state();
        if (kind == State::Idle) {
            acquisition_ = std::get<AcquireSecret>(pending.command);
            deadline_ =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(acquisition_->wait_ms);
            advance<Event::Acquire>();
        } else if (kind == State::Held)
            advance<Event::Finish>();
        else {
            std::fputs("native secret file duplicate work\n", stderr);
            std::terminate();
        }
        in_flight_.emplace(std::move(pending.done));
        issue_file(std::move(pending.command));
    }
    void pump() {
        if (phase_.state() != State::Idle || pending_.empty())
            return;
        auto pending = std::move(pending_.front());
        pending_.pop_front();
        start(std::move(pending));
    }
    void complete(SecretReply result) noexcept {
        acquisition_.reset();
        auto done = std::move(*in_flight_);
        in_flight_.reset();
        done(std::move(result));
        pump();
    }
    void settle(flux_foundry::result_t<SecretReply, FileFlowError> reply) noexcept {
        auto kind = phase_.state();
        SecretReply result = StoreFailure{StoreCode::unavailable};
        if (reply.has_value())
            result = std::move(reply.value());
        else {
            // FF creation/admission refusal has no outstanding worker. On a
            // finishing failure the held transaction must not leak its fence.
            auto writer = lease::access::make_rw(*state_);
            writer.write([](SecretFileState& value) { value.abandon(); });
            result = StoreFailure{StoreCode::unavailable, reply.error().system};
        }
        if (kind == State::Reading) {
            if (auto* acquired = std::get_if<SecretAcquired>(&result)) {
                held_ = acquired->id;
                advance<Event::Opened>();
            } else if (auto* failure = std::get_if<StoreFailure>(&result);
                       failure && failure->code == StoreCode::busy && acquisition_ &&
                       acquisition_->wait_ms && std::chrono::steady_clock::now() < deadline_) {
                advance<Event::ReadBusy>();
                auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                deadline_ - std::chrono::steady_clock::now())
                                .count();
                auto delay = std::uint32_t(std::clamp<std::int64_t>(left, 1, 25));
                auto runner = flux_foundry::make_fast_runner_view(
                    delay_flow, DelayReceiver{shared_from_this()});
                runner(DelayPlan{loop_, delay});
                return;
            } else
                advance<Event::ReadFailed>();
        } else if (kind == State::Finishing) {
            held_ = {};
            advance<Event::Finished>();
        } else {
            std::fputs("native secret file unsolicited join\n", stderr);
            std::terminate();
        }
        complete(std::move(result));
    }
    void submit(SecretCommand command, Done done) {
        if (phase_.state() == State::Closed) {
            done(StoreFailure{StoreCode::closed});
            return;
        }
        if (std::holds_alternative<AcquireSecret>(command)) {
            if (phase_.state() == State::Idle && pending_.empty()) {
                start({std::move(command), std::move(done)});
                return;
            }
            if (pending_.size() >= capacity_) {
                done(StoreFailure{StoreCode::busy});
                return;
            }
            pending_.push_back({std::move(command), std::move(done)});
            return;
        }
        auto id = std::holds_alternative<CommitSecret>(command)
                      ? std::get<CommitSecret>(command).id
                      : std::get<ReleaseSecret>(command).id;
        if (phase_.state() != State::Held || !id.value || id.value != held_.value) {
            done(StoreFailure{StoreCode::invalid});
            return;
        }
        start({std::move(command), std::move(done)});
    }

  public:
    HostSecretPort(uv_loop_t* loop, std::string root, SecretKeys keys, std::size_t capacity)
        : loop_(loop), state_(std::make_unique<SecretFileState>(std::move(root), std::move(keys))),
          capacity_(capacity) {}
    ~HostSecretPort() override {
        if (phase_.state() == State::Idle)
            advance<Event::Close>();
        else if (phase_.state() != State::Closed)
            std::fputs("native secret file owner destroyed with unsettled transaction\n", stderr);
    }
    portal::invocation<SecretReply> exchange(SecretCommand command) override {
        return portal::erase_invocation(portal::make_invocation<SecretReply>(
            shared_from_this(),
            [command = std::move(command)](HostSecretPort& owner, auto token) mutable noexcept {
                owner.submit(std::move(command),
                             [token = std::move(token)](SecretReply result) mutable noexcept {
                                 token.finish(portal::async_result<SecretReply>(std::move(result)));
                             });
                return portal::async_submission::accept();
            }));
    }
    StoreStatus abandon_unsubmitted(SecretNumber id) noexcept override {
        if (phase_.state() != State::Held || !id.value || id.value != held_.value)
            return StoreFailure{StoreCode::invalid};
        {
            auto writer = lease::access::make_rw(*state_);
            writer.write([](SecretFileState& value) { value.abandon(); });
        }
        // Release the authority before a queued acquisition can start.
        held_ = {};
        advance<Event::Abandon>();
        pump();
        return {};
    }
    bool quiescent() const noexcept {
        return phase_.state() == State::Idle && pending_.empty();
    }
};
}
