#pragma once
#include "access_runtime.hpp"
#include "pal_native/model_assembly.hpp"
#include "../../../execution/owner_cell.hpp"
#include <algorithm>
#include <set>
#include <limits>
namespace pal::native_v1::model::subscription {
// The model image decorates one erased shape service. The resident never
// distinguishes auth profiles, and the shape only receives typed headers
// plus an opaque connection binding for this generation request.
class AccessService final : public Service {
    struct Context : std::enable_shared_from_this<Context> {
        OwnedService inner;
        std::shared_ptr<SubscriptionAccess> access;
        execution::OwnerCell<std::set<std::uint64_t>> settling;
        struct Ticket {
            std::size_t slot;
            std::uint64_t incarnation;
        };
        using Payload = std::variant<Generate, Failure>;
        struct Slot {
            std::uint64_t incarnation = 0;
            std::optional<Payload> payload;
        };
        execution::OwnerCell<std::vector<Slot>> continuations;
        std::uint64_t next_ticket = 1;
        // Only request/failure values reside here. The Portal completion
        // token stays in the FF receiver, so the owner never forms a cycle
        // with its own invocation state.
        template <class T> std::variant<Ticket, T> stage(T value) {
            if (next_ticket == std::numeric_limits<std::uint64_t>::max())
                return std::move(value);
            return continuations.write(
                [id = next_ticket++, value = std::move(value)](auto& slots) mutable {
                    auto it = std::find_if(slots.begin(), slots.end(),
                                           [](auto const& slot) { return !slot.payload; });
                    auto index = static_cast<std::size_t>(it - slots.begin());
                    if (it == slots.end())
                        slots.emplace_back();
                    slots[index].incarnation = id;
                    slots[index].payload.emplace(std::move(value));
                    return Ticket{index, id};
                });
        }
        template <class T> T take(Ticket ticket) {
            return continuations.write([ticket](auto& slots) {
                if (ticket.slot >= slots.size())
                    std::terminate();
                auto& slot = slots[ticket.slot];
                if (slot.incarnation != ticket.incarnation || !slot.payload ||
                    !std::holds_alternative<T>(*slot.payload))
                    std::terminate();
                auto value = std::get<T>(std::move(*slot.payload));
                slot.payload.reset();
                return value;
            });
        }
        bool pending(std::uint64_t id) const {
            return settling.read([id](auto const& values) { return values.contains(id); });
        }
        bool begin(std::uint64_t id) {
            return settling.write([id](auto& values) { return values.insert(id).second; });
        }
        void finish(std::uint64_t id) {
            settling.write([id](auto& values) { values.erase(id); });
        }
        bool drained() const {
            return settling.read([](auto const& values) { return values.empty(); }) &&
                   continuations.read([](auto const& slots) {
                       return std::none_of(slots.begin(), slots.end(),
                                           [](auto const& slot) { return bool(slot.payload); });
                   });
        }
        Context(OwnedService service, std::shared_ptr<SubscriptionAccess> policy)
            : inner(std::move(service)), access(std::move(policy)) {}
    };
    std::shared_ptr<Context> context_;
    template <class R>
    static constexpr auto flow =
        flux_foundry::make_blueprint<portal::invocation<R>, portal::async_error>() |
        ff_static::await_inline<portal::ff::invocation_awaitable<portal::invocation<R>>>() |
        flux_foundry::end();
    template <class R, class Handler>
    static void invoke(portal::invocation<R> operation, Handler handler) {
        static_assert(std::is_nothrow_copy_constructible_v<Handler>,
                      "access receiver must carry only value tickets and context pins");
        struct Receiver {
            using value_type = flux_foundry::result_t<R, portal::async_error>;
            Handler handler;
            void emplace(value_type&& result) noexcept {
                handler(std::move(result));
            }
        };
        auto runner = flux_foundry::make_fast_runner_view(flow<R>, Receiver{std::move(handler)});
        runner(std::move(operation));
    }
    template <class R, class Token>
    static void forward(flux_foundry::result_t<R, portal::async_error> value, Token done,
                        Extent extent) noexcept {
        if (value.has_value())
            done.finish(portal::async_result<R>(std::move(value.value())));
        else
            done.finish(portal::async_result<R>(R(shapes::failure(
                FailureKind::unavailable, extent, "native model access invocation refused"))));
    }
    portal::invocation<GenerateResult> authorize(Generate command) {
        return portal::erase_invocation(portal::make_invocation<GenerateResult>(
            context_, [command = std::move(command)](Context& ctx, auto done) mutable noexcept {
                if (command.authorization) {
                    done.finish(portal::async_result<GenerateResult>(GenerateResult(
                        access_failure("unbound_authorization", FailureKind::invalid_request))));
                    return portal::async_submission::accept();
                }
                auto staged = ctx.stage(std::move(command));
                if (!std::holds_alternative<Context::Ticket>(staged)) {
                    done.finish(portal::async_result<GenerateResult>(GenerateResult(access_failure(
                        "access_continuation_exhausted", FailureKind::unavailable))));
                    return portal::async_submission::accept();
                }
                invoke(
                    ctx.access->exchange(AccessIntent::authorize),
                    [owner = ctx.shared_from_this(), ticket = std::get<Context::Ticket>(staged),
                     done =
                         std::move(done)](flux_foundry::result_t<AccessReply, portal::async_error>
                                              value) mutable noexcept {
                        auto command = owner->template take<Generate>(ticket);
                        if (!value.has_value()) {
                            done.finish(
                                portal::async_result<GenerateResult>(GenerateResult(access_failure(
                                    "secret_store_unavailable", FailureKind::unavailable))));
                            return;
                        }
                        auto result = std::move(value.value());
                        if (auto* failure = std::get_if<Failure>(&result)) {
                            done.finish(portal::async_result<GenerateResult>(
                                GenerateResult(std::move(*failure))));
                            return;
                        }
                        auto* granted = std::get_if<AccessAuthorization>(&result);
                        if (!granted) {
                            done.finish(portal::async_result<GenerateResult>(GenerateResult(
                                access_failure("invalid_access_receipt", FailureKind::protocol))));
                            return;
                        }
                        command.authorization = std::move(*granted);
                        invoke(owner->inner->generate(std::move(command)),
                               [owner, done = std::move(done)](
                                   flux_foundry::result_t<GenerateResult, portal::async_error>
                                       result) mutable noexcept {
                                   forward(std::move(result), std::move(done),
                                           Extent::not_submitted);
                               });
                    });
                return portal::async_submission::accept();
            }));
    }
    portal::invocation<Observation> observe(Next command) {
        return portal::erase_invocation(portal::make_invocation<Observation>(
            context_, [command](Context& ctx, auto done) mutable noexcept {
                if (ctx.pending(command.id.value)) {
                    done.finish(portal::async_result<Observation>(
                        Observation(shapes::failure(FailureKind::unavailable, Extent::unknown,
                                                    "access failure settlement pending"))));
                    return portal::async_submission::accept();
                }
                invoke(
                    ctx.inner->next(command),
                    [owner = ctx.shared_from_this(), id = command.id.value, done = std::move(done)](
                        flux_foundry::result_t<Observation, portal::async_error>
                            value) mutable noexcept {
                        if (!value.has_value()) {
                            auto failure = classify_generation_failure(
                                shapes::failure(FailureKind::unavailable, Extent::unknown,
                                                "native model pull refused"));
                            done.finish(
                                portal::async_result<Observation>(Observation(std::move(failure))));
                            return;
                        }
                        auto result = std::move(value.value());
                        auto* failed = std::get_if<Failure>(&result);
                        if (!failed) {
                            done.finish(portal::async_result<Observation>(std::move(result)));
                            return;
                        }
                        auto failure = classify_generation_failure(std::move(*failed));
                        if (!failure.access || failure.access->code != quota_code) {
                            done.finish(
                                portal::async_result<Observation>(Observation(std::move(failure))));
                            return;
                        }
                        if (!owner->begin(id)) {
                            done.finish(portal::async_result<Observation>(Observation(
                                shapes::failure(FailureKind::protocol, Extent::submitted,
                                                "duplicate quota settlement"))));
                            return;
                        }
                        auto staged = owner->stage(std::move(failure));
                        if (auto* rejected = std::get_if<Failure>(&staged)) {
                            rejected->access->pause = AccessPauseReceipt::failed;
                            rejected->diagnostic =
                                "subscription usage pause continuation exhausted";
                            owner->finish(id);
                            done.finish(portal::async_result<Observation>(
                                Observation(std::move(*rejected))));
                            return;
                        }
                        invoke(
                            owner->access->exchange(AccessIntent::pause),
                            [owner, id, ticket = std::get<Context::Ticket>(staged),
                             done = std::move(done)](
                                flux_foundry::result_t<AccessReply, portal::async_error>
                                    paused) mutable noexcept {
                                auto failure = owner->template take<Failure>(ticket);
                                bool persisted = false;
                                if (paused.has_value()) {
                                    auto changed = std::get_if<AccessChanged>(&paused.value());
                                    persisted = changed && changed->changed;
                                }
                                failure.access->pause = persisted ? AccessPauseReceipt::persisted
                                                                  : AccessPauseReceipt::failed;
                                if (!persisted)
                                    failure.diagnostic =
                                        "subscription usage pause could not be durably persisted";
                                owner->finish(id);
                                done.finish(portal::async_result<Observation>(
                                    Observation(std::move(failure))));
                            });
                    });
                return portal::async_submission::accept();
            }));
    }
    template <class R, class A>
    portal::invocation<R> route(A command, portal::invocation<R> (Service::*method)(A)) {
        if constexpr (std::is_same_v<A, Generate>)
            return authorize(std::move(command));
        else if constexpr (std::is_same_v<A, Next>)
            return observe(std::move(command));
        else if constexpr (std::is_same_v<A, Close> || std::is_same_v<A, Cancel>) {
            // Check at invocation start, not at preparation: a lower terminal
            // may have joined and started its durable quota effect in between.
            return portal::erase_invocation(portal::make_invocation<R>(
                context_,
                [command = std::move(command), method](Context& ctx, auto done) mutable noexcept {
                    if (ctx.pending(command.id.value)) {
                        if constexpr (std::is_same_v<A, Cancel>)
                            done.finish(portal::async_result<R>(R(CancelSignalled{})));
                        else
                            done.finish(portal::async_result<R>(
                                R(shapes::failure(FailureKind::unavailable, Extent::unknown,
                                                  "access failure settlement pending"))));
                        return portal::async_submission::accept();
                    }
                    invoke(((*ctx.inner).*method)(std::move(command)),
                           [owner = ctx.shared_from_this(),
                            done = std::move(done)](flux_foundry::result_t<R, portal::async_error>
                                                        result) mutable noexcept {
                               forward(std::move(result), std::move(done), Extent::unknown);
                           });
                    return portal::async_submission::accept();
                }));
        } else
            return ((*context_->inner).*method)(std::move(command));
    }

  public:
    AccessService(OwnedService inner, std::shared_ptr<SubscriptionAccess> access)
        : context_(std::make_shared<Context>(std::move(inner), std::move(access))) {}
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    portal::invocation<Result> Name(Argument command) override {                                   \
        return route(std::move(command), &Service::Name);                                          \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    bool quiescent() const noexcept override {
        return context_->drained() && context_->inner->quiescent();
    }
};
inline void destroy_access_service(Service* service) noexcept {
    delete service;
}
}
