#pragma once
#include "retry_policy.hpp"
#include "pal_native/model_registry.hpp"
#define SM_DEF "retry_attempt_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::retry {
struct AttemptMachine final : jacquard::ModelRetryAttemptPhase::Machine<AttemptMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, AttemptMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(AttemptMachine::validate_rulebook());

// Model-owned lower evidence is the only input to retransmission policy.
// Model-specific credential decisions arrive as a typed retryability fact;
// the resident need not interpret model or shape identifiers.
inline Input rejected(Failure const& value, bool accepted, bool semantic, std::uint32_t attempt,
                      std::uint32_t limit, std::uint32_t entropy) noexcept {
    Input input{Reason::unknown, value.kind, value.extent, value.http_status.value_or(0),
                Access::none,    false,      accepted,     semantic,
                attempt,         limit,      entropy};
    if (value.access)
        input.access = value.access->retryable ? Access::retryable : Access::request;
    if (value.provider_detail.is_object()) {
        auto item = value.provider_detail.find("error");
        if (item != value.provider_detail.end() && item->is_object()) {
            auto code = item->find("code");
            input.item_conflict =
                code != item->end() && code->is_string() && *code == "item_conflict";
        }
    }
    return input;
}

// A logical request retains its exact service generation and projected IR.
// Only an explicit lower rejection followed by physical close may produce
// a new attempt. The host's owner lane owns this value; callers receive
// detached receipts, never a mutable attempt reference.
class Attempt final {
  public:
    using State = AttemptMachine::State;

  private:
    using Event = AttemptMachine::Event;
    AttemptMachine phase_;
    BoundService service_;
    Generate command_;
    std::uint32_t limit_, index_ = 0;
    std::uint32_t entropy_;
    std::optional<StreamId> lower_;
    std::uint32_t delay_ = 0;
    bool accepted_ = false, semantic_ = false, cancelled_ = false, issued_ = true;

    template <Event E> void advance() noexcept {
        if (!phase_.dispatch<E>())
            std::terminate();
    }

  public:
    Attempt(BoundService service, Generate command, std::uint32_t limit, std::uint32_t entropy)
        : service_(std::move(service)), command_(std::move(command)), limit_(limit),
          entropy_(entropy) {
        if (!service_.admits_new() || !command_.request || !limit_)
            std::terminate();
    }
    State state() const noexcept {
        return phase_.state();
    }
    bool cancelled() const noexcept {
        return cancelled_;
    }
    bool accepted() const noexcept {
        return accepted_;
    }
    std::uint32_t index() const noexcept {
        return index_;
    }
    std::uint32_t delay_ms() const noexcept {
        return delay_;
    }
    std::optional<StreamId> lower() const noexcept {
        return lower_;
    }
    BoundService service() const noexcept {
        return service_;
    }
    std::string response_id() const {
        return index_ ? command_.response_message_id + "-retry-" + std::to_string(index_)
                      : command_.response_message_id;
    }
    std::optional<BoundInvocation<GenerateResult>> opening() {
        if (state() != State::Opening || cancelled_ || lower_ || !index_ || issued_)
            return {};
        issued_ = true;
        auto result = command_;
        result.response_message_id = response_id();
        return service_.continue_generation(std::move(result));
    }
    void opened(StreamId lower) noexcept {
        if (lower_ || !lower.value || !issued_)
            std::terminate();
        lower_ = lower;
        advance<Event::Opened>();
    }
    void observe(Observation const& value) noexcept {
        if (state() != State::Active)
            std::terminate();
        if (auto* activity = std::get_if<Activity>(&value)) {
            accepted_ = accepted_ ||
                        (activity->http_status && *activity->http_status >= 200 &&
                         *activity->http_status < 300) ||
                        bool(activity->wire_send) || activity->first_socket_frame;
        } else if (!std::holds_alternative<Failure>(value) &&
                   !std::holds_alternative<Cancelled>(value)) {
            semantic_ = true;
        }
    }
    Decision reject(Failure const& error) noexcept {
        if (!issued_ || (state() != State::Opening && state() != State::Active))
            std::terminate();
        auto decision = compile(rejected(error, accepted_, semantic_, index_, limit_, entropy_));
        if (cancelled_)
            decision = {decision.reason, decision.provider_started, false, 0};
        delay_ = decision.delay_ms;
        if (decision.retry) {
            if (lower_)
                advance<Event::Rejected>();
            else
                advance<Event::RejectedBeforeOpen>();
        } else if (lower_)
            advance<Event::Completed>();
        else
            advance<Event::Refused>();
        return decision;
    }
    void complete() noexcept {
        advance<Event::Completed>();
    }
    void rejected_joined(bool physical) noexcept {
        if (!lower_)
            std::terminate();
        if (physical) {
            lower_.reset();
            advance<Event::JoinedRejected>();
            if (cancelled_)
                advance<Event::Abandon>();
        } else
            advance<Event::JoinFailed>();
    }
    void request_cancel() noexcept {
        cancelled_ = true;
        if (state() == State::Ready)
            advance<Event::Abandon>();
    }
    bool begin_delay() noexcept {
        if (state() != State::Ready || cancelled_ || lower_ || !delay_)
            return false;
        advance<Event::BeginDelay>();
        return true;
    }
    bool delay_joined(bool elapsed) noexcept {
        if (state() != State::Waiting || lower_)
            std::terminate();
        if (!elapsed || cancelled_) {
            advance<Event::DelayFailed>();
            return false;
        }
        if (index_ >= limit_ - 1)
            std::terminate();
        ++index_;
        // Bounded deterministic entropy derivation; no shared RNG or lock.
        entropy_ = static_cast<std::uint32_t>((std::uint64_t(entropy_) * 48271u + 1u) % 1000001u);
        delay_ = 0;
        issued_ = false;
        advance<Event::Elapsed>();
        return true;
    }
    void retire(bool physical) noexcept {
        if (lower_ && !physical)
            std::terminate();
        lower_.reset();
        advance<Event::Retire>();
    }
};
}
