#pragma once
#include "../include/pal_native/storage/owner.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "../include/pal_native/transfer.hpp"
#include "async_observation.hpp"
#include "pal_native/static_flow.hpp"
#include <uv.h>
#include <functional>
#include <map>
#define SM_DEF "model_delay_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
struct DelayFlowError {
    int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::model::DelayFlowError> {
    static auto make() noexcept {
        return pal::native_v1::model::DelayFlowError{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::model::DelayFlowError> {
    static auto make(int status) noexcept {
        return pal::native_v1::model::DelayFlowError{status};
    }
};
}
namespace pal::native_v1::model {
struct DelayMachine final : jacquard::ModelDelayPhase::Machine<DelayMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(DelayMachine::validate_rulebook());

// Sole FF owner. Only the libuv adapter holds the physical timer pointer;
// C++ callers and the consumer possess an exact monotonic ticket.
class DelayBook {
    using State = DelayMachine::State;
    using Event = DelayMachine::Event;
    struct Entry {
        DelayMachine phase;
        std::optional<PollWake> wake;
        std::function<void(HostNumber, DelayTaken)> completion;
        uv_timer_t* active = nullptr; // libuv handle borrowed only on its owner lane
        DelayOutcome outcome = DelayOutcome::failed;
        int system = 0;
        explicit Entry(std::function<void(HostNumber, DelayTaken)> callback)
            : completion(transfer::move(callback)) {}
        void close_as(DelayOutcome value, int error) noexcept {
            bool advanced = value == DelayOutcome::elapsed     ? phase.dispatch<Event::Expire>()
                            : value == DelayOutcome::cancelled ? phase.dispatch<Event::Cancel>()
                                                               : phase.dispatch<Event::Fail>();
            if (!advanced)
                std::terminate();
            outcome = value;
            system = error;
        }
    };
    struct Plan {
        uv_loop_t* loop;
        Entry* entry;
        std::uint32_t ms;
    };
    using FlowError = DelayFlowError;
    class Awaitable final
        : public flux_foundry::fast_awaitable_base<Awaitable, DelayOutcome, FlowError> {
        std::optional<Plan> plan_;
        uv_timer_t timer_{};
        static void closed(uv_handle_t* handle) noexcept {
            auto* self = static_cast<Awaitable*>(handle->data);
            auto* entry = self->plan_->entry;
            entry->active = nullptr;
            auto outcome = entry->outcome;
            auto system = entry->system;
            if (system)
                self->resume(async_result_type(flux_foundry::error_tag, FlowError{system}));
            else
                self->resume(async_result_type(flux_foundry::value_tag, outcome));
        }
        static void fired(uv_timer_t* timer) noexcept {
            auto* self = static_cast<Awaitable*>(timer->data);
            self->plan_->entry->close_as(DelayOutcome::elapsed, 0);
            uv_timer_stop(timer);
            uv_close(interop::uv_handle(timer), closed);
        }

      public:
        using async_result_type = flux_foundry::result_t<DelayOutcome, FlowError>;
        explicit Awaitable(flux_foundry::result_t<Plan, FlowError> input) noexcept {
            if (input.has_value())
                plan_.emplace(transfer::move(input).value());
        }
        bool available() const noexcept {
            return bool(plan_);
        }
        int submit() noexcept {
            auto* entry = plan_->entry;
            int status = uv_timer_init(plan_->loop, &timer_);
            if (status) {
                entry->close_as(DelayOutcome::failed, status);
                resume(async_result_type(flux_foundry::error_tag, FlowError{status}));
                return 0;
            }
            entry->active = &timer_;
            uv_handle_set_data(interop::uv_handle(&timer_), this);
            status = uv_timer_start(&timer_, fired, plan_->ms, 0);
            if (status) {
                entry->close_as(DelayOutcome::failed, status);
                uv_close(interop::uv_handle(&timer_), closed);
            }
            return 0;
        }
        static void cancel(Entry* entry) noexcept {
            if (!entry->active || entry->phase.state() != State::Scheduled)
                std::terminate();
            entry->close_as(DelayOutcome::cancelled, 0);
            uv_timer_stop(entry->active);
            uv_close(interop::uv_handle(entry->active), closed);
        }
    };
    inline static const auto flow = flux_foundry::make_blueprint<Plan, FlowError>() |
                                    ff_static::await_inline<Awaitable>() | flux_foundry::end();
    using Entries = std::map<std::uint64_t, std::unique_ptr<Entry>>;
    uv_loop_t* loop_;
    std::size_t capacity_;
    Entries entries_;
    std::uint64_t next_ = 1;
    bool draining_ = false;
    std::optional<std::function<void()>> drained_;
    struct Receiver {
        using value_type = flux_foundry::result_t<DelayOutcome, FlowError>;
        DelayBook* owner;
        std::uint64_t id;
        void emplace(value_type value) noexcept {
            owner->joined(id, transfer::move(value));
        }
    };
    void finish_drain() {
        if (!draining_ || !drained_)
            return;
        for (auto item = entries_.begin(); item != entries_.end(); ++item)
            if (item->second->phase.state() != State::Ready)
                return;
        for (auto item = entries_.begin(); item != entries_.end(); ++item)
            if (!item->second->phase.dispatch<Event::Consume>())
                std::terminate();
        entries_.clear();
        auto callback = *std::exchange(drained_, std::nullopt);
        callback();
    }
    void joined(std::uint64_t id, flux_foundry::result_t<DelayOutcome, FlowError> value) noexcept {
        auto found = entries_.find(id);
        if (found == entries_.end())
            std::terminate();
        auto* entry = found->second.get();
        if (!value.has_value() && entry->phase.state() == State::Scheduled && !entry->active)
            entry->close_as(DelayOutcome::failed, value.error().system);
        if (entry->active || !entry->phase.dispatch<Event::Join>())
            std::terminate();
        if (value.has_value()) {
            if (value.value() != entry->outcome || entry->system)
                std::terminate();
        } else {
            if (entry->outcome != DelayOutcome::failed || entry->system != value.error().system)
                std::terminate();
        }
        if (entry->completion) {
            auto done = std::exchange(entry->completion, {});
            DelayTaken result{{}, entry->outcome, entry->system};
            if (!entry->phase.dispatch<Event::Consume>())
                std::terminate();
            entries_.erase(found);
            done(HostNumber{id}, result);
        } else {
            if (!entry->wake)
                std::terminate();
            entry->wake->notify();
        }
        finish_drain();
    }

  public:
    DelayBook(uv_loop_t* loop, std::size_t capacity) : loop_(loop), capacity_(capacity) {}
    bool empty() const noexcept {
        return entries_.empty();
    }
    DelayOpened begin(DelayMilliseconds delay,
                      std::function<void(HostNumber, DelayTaken)> completion) {
        if (draining_)
            return {{PollCode::unavailable}};
        if (!delay.value || delay.value > 40000)
            return {{PollCode::refused}};
        if (!next_ || entries_.size() >= capacity_)
            return {{PollCode::overflow}};
        auto entry = storage::try_owner<Entry>(transfer::move(completion));
        if (!entry)
            return {{PollCode::unavailable}};
        if (!entry->completion) {
            entry->wake.emplace();
            if (!entry->wake->status())
                return {entry->wake->status()};
        }
        auto fd = entry->wake ? entry->wake->fd() : -1;
        auto id = next_++;
        auto inserted = entries_.emplace(id, transfer::move(entry));
        if (!inserted.second)
            std::terminate();
        auto runner = flux_foundry::make_fast_runner_view(flow, Receiver{this, id});
        runner(Plan{loop_, inserted.first->second.get(), delay.value});
        return {{}, HostNumber{id}, fd};
    }
    PollStatus cancel(HostNumber id) noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end())
            return {PollCode::missing};
        auto* entry = found->second.get();
        if (entry->phase.state() == State::Scheduled)
            Awaitable::cancel(entry);
        return {};
    }
    DelayTaken take(HostNumber id) noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end())
            return {{PollCode::missing}};
        auto* entry = found->second.get();
        if (entry->phase.state() != State::Ready)
            return {{PollCode::busy}};
        if (!entry->wake)
            return {{PollCode::refused}};
        auto [status, signalled] = entry->wake->signal();
        if (!signalled)
            return {{PollCode::busy}};
        DelayTaken result{status, entry->outcome, entry->system};
        if (!entry->phase.dispatch<Event::Consume>())
            std::terminate();
        entries_.erase(found);
        return result;
    }
    void drain(std::function<void()> done) {
        if (draining_)
            std::terminate();
        draining_ = true;
        if (done)
            drained_.emplace(transfer::move(done));
        for (auto item = entries_.begin(); item != entries_.end(); ++item)
            if (item->second->phase.state() == State::Scheduled)
                Awaitable::cancel(item->second.get());
        finish_drain();
    }
};
}
