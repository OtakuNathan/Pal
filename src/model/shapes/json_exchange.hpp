#pragma once

#include "model_failure.hpp"
#include "shape_validation.hpp"
#include <type_traits>
#include <openssl/crypto.h>
#define SM_DEF "json_exchange_phase.inc"
#include "jacquard/machine.hpp"

// A one-shot operation uses the same borrowed HttpIo and owner loop. It
// joins the physical terminal before settling the typed Portal invocation.
// This is not an additional scheduler, or a provider-specific HTTP port.
namespace pal::native_v1::model::shapes {

enum class JoinState { joined, unresolved };
struct ExchangeHead {
    std::optional<unsigned> status;
    std::string request_id;
};
struct JsonExchangeMachine final : jacquard::JsonExchangePhase::Machine<JsonExchangeMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, JsonExchangeMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(JsonExchangeMachine::validate_rulebook());
[[noreturn]] inline void json_exchange_invariant() noexcept {
    std::fputs("native JSON exchange invariant\n", stderr);
    std::terminate();
}

// The operation is owned by its admission owner. Each lower next gets a
// distinct move-owned receiver containing only that owner's exact route.
class JsonExchangeBase {
  public:
    virtual void start(http::RequestId) noexcept = 0;
    virtual void resume(http::Observation) noexcept = 0;
    virtual bool settled() const noexcept = 0;
    virtual ~JsonExchangeBase() = default;
};
template <class Result, auto Decode, class Completion, class ReceiverFactory,
          bool Sensitive = false>
class JsonExchange final : public JsonExchangeBase {
    static_assert(std::is_nothrow_move_constructible_v<Completion>);
    static constexpr bool has_head =
        std::is_nothrow_invocable_v<Completion&, Result, JoinState, ExchangeHead>;
    static_assert(has_head || std::is_nothrow_invocable_v<Completion&, Result, JoinState>);
    static_assert(std::is_nothrow_move_constructible_v<Result>);
    static_assert(std::is_nothrow_invocable_r_v<Result, decltype(Decode), ir::Json>);
    JsonExchangeMachine phase_;
    std::shared_ptr<HttpIo> io_;
    http::RequestId id_{0};
    std::optional<unsigned> status_;
    std::string request_id_;
    std::string body_;
    std::optional<Failure> rejected_;
    std::optional<Completion> complete_;
    ReceiverFactory receiver_;

    void settle(Result result, JoinState joined) noexcept {
        bool transitioned =
            joined == JoinState::joined
                ? phase_.template dispatch<JsonExchangeMachine::Event::Join>()
                : phase_.template dispatch<JsonExchangeMachine::Event::Unresolved>();
        if (!transitioned || !complete_)
            json_exchange_invariant();
        auto callback = std::move(*complete_);
        complete_.reset();
        if constexpr (has_head)
            callback(std::move(result), joined, ExchangeHead{status_, std::move(request_id_)});
        else
            callback(std::move(result), joined);
    }
    bool next() noexcept {
        auto receiver = receiver_();
        return receiver && io_->next(id_, std::move(receiver)) == http::NextAdmission::queued;
    }
    void pull() noexcept {
        if (next())
            return;
        // A refused receiver never owns the exchange. Keep its state and
        // attempt the exact lower cancellation/join, not a new submission.
        reject(failure(FailureKind::unavailable, Extent::unknown));
        if (next())
            return;
        settle(failure(FailureKind::unavailable, Extent::unknown), JoinState::unresolved);
    }
    void reject(Failure reason) noexcept {
        if (phase_.state() != JsonExchangeMachine::State::Rejecting) {
            if (!phase_.template dispatch<JsonExchangeMachine::Event::Reject>())
                json_exchange_invariant();
            rejected_.emplace(std::move(reason));
        }
        (void)io_->cancel(id_);
    }
    Result terminal(http::Observation&& value) noexcept {
        if (auto* f = std::get_if<http::Failure>(&value))
            return lower_failure(*f);
        if (rejected_)
            return std::move(*rejected_);
        if (std::holds_alternative<http::Cancelled>(value))
            return failure(FailureKind::transport, status_ ? Extent::submitted : Extent::unknown);
        if (!status_)
            return failure(FailureKind::protocol, Extent::unknown);
        if (*status_ < 200 || *status_ >= 300) {
            auto f = failure(FailureKind::provider, Extent::submitted);
            f.http_status = status_;
            attach_provider_detail(f, ir::parse_json(body_));
            return f;
        }
        auto parsed = ir::parse_json(body_);
        if (auto* error = std::get_if<ir::Error>(&parsed))
            return ir_protocol_failure(*error);
        return Decode(std::get<0>(std::move(parsed)));
    }

  public:
    JsonExchange(std::shared_ptr<HttpIo> io, Completion completion, ReceiverFactory receiver)
        : io_(std::move(io)), complete_(std::move(completion)), receiver_(std::move(receiver)) {}
    ~JsonExchange() override {
        if constexpr (Sensitive)
            if (!body_.empty())
                OPENSSL_cleanse(body_.data(), body_.size());
    }
    bool settled() const noexcept override {
        return !complete_;
    }
    void start(http::RequestId id) noexcept override {
        if (id_.value || !id.value)
            json_exchange_invariant();
        id_ = id;
        pull();
    }
    void resume(http::Observation value) noexcept override {
        if (!complete_)
            json_exchange_invariant();
        if (std::holds_alternative<http::End>(value) ||
            std::holds_alternative<http::Failure>(value) ||
            std::holds_alternative<http::Cancelled>(value)) {
            settle(terminal(std::move(value)), JoinState::joined);
            return;
        }
        if (phase_.state() != JsonExchangeMachine::State::Rejecting) {
            if (auto* head = std::get_if<http::Head>(&value)) {
                if (head->framing != http::ReceivedFraming::bytes ||
                    !phase_.template dispatch<JsonExchangeMachine::Event::Head>())
                    reject(failure(FailureKind::protocol, Extent::submitted));
                else {
                    status_ = head->status;
                    if constexpr (has_head)
                        for (auto const& field : head->headers) {
                            if (field.name == "x-request-id" || field.name == "X-Request-ID" ||
                                field.name == "X-Request-Id") {
                                request_id_ = field.value;
                                break;
                            }
                        }
                }
            } else if (auto* chunk = std::get_if<http::Chunk>(&value)) {
                if (phase_.state() != JsonExchangeMachine::State::Receiving)
                    reject(failure(FailureKind::protocol, Extent::unknown));
                else
                    body_.append(chunk->bytes);
            } else if (!std::holds_alternative<http::Activity>(value))
                reject(
                    failure(FailureKind::protocol, status_ ? Extent::submitted : Extent::unknown));
        }
        pull();
    }
};
}
