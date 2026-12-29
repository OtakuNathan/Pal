#pragma once
#include "../pending_command.hpp"
#include "../../../include/pal_native/transfer.hpp"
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
class AccessService final {
    struct Context {
        OwnedService inner;
        flux_foundry::lite_ptr<SubscriptionAccess> access;
        struct Ticket {
            std::size_t slot;
            std::uint64_t incarnation;
        };
        using Payload = std::variant<Generate, Failure>;
        struct Slot {
            std::uint64_t incarnation = 0;
            std::optional<Payload> payload;
        };
        // Only request/failure values reside here. The lane completion remains
        // in the FF receiver, never in the context that owns the invocation.
        struct Pending {
            std::uint64_t id;
        };
        struct Begin {
            std::uint64_t id;
        };
        struct Finish {
            std::uint64_t id;
        };
        struct Drained {};
        template <class T> struct Take {
            Ticket ticket;
        };
        struct Ledger {
            std::vector<Slot> slots;
            std::set<std::uint64_t> settling;
            std::uint64_t next_ticket = 1;
            template <class T>
                requires(std::same_as<T, Generate> || std::same_as<T, Failure>)
            std::variant<Ticket, T> apply(T value) {
                if (next_ticket == std::numeric_limits<std::uint64_t>::max())
                    return transfer::move(value);
                std::size_t index = 0;
                while (index < slots.size() && slots[index].payload)
                    ++index;
                if (index == slots.size())
                    slots.emplace_back();
                auto id = next_ticket++;
                slots[index].incarnation = id;
                slots[index].payload.emplace(transfer::move(value));
                return Ticket{index, id};
            }
            template <class T> T apply(Take<T> requested) {
                auto ticket = requested.ticket;
                if (ticket.slot >= slots.size())
                    std::terminate();
                auto* slot = &slots[ticket.slot];
                if (slot->incarnation != ticket.incarnation || !slot->payload ||
                    !std::holds_alternative<T>(*slot->payload))
                    std::terminate();
                return std::get<T>(*std::exchange(slot->payload, std::nullopt));
            }
            bool query(Pending p) const {
                return settling.contains(p.id);
            }
            bool apply(Begin p) {
                return settling.insert(p.id).second;
            }
            void apply(Finish p) {
                settling.erase(p.id);
            }
            bool query(Drained) const {
                if (!settling.empty())
                    return false;
                for (auto it = slots.begin(); it != slots.end(); ++it)
                    if (it->payload)
                        return false;
                return true;
            }
        };
        execution::OwnerCell<Ledger> ledger;
        template <class T> std::variant<Ticket, T> stage(T value) {
            return ledger.apply(transfer::move(value));
        }
        template <class T> T take(Ticket ticket) {
            return ledger.apply(Take<T>{ticket});
        }
        bool pending(std::uint64_t id) const {
            return ledger.query(Pending{id});
        }
        bool begin(std::uint64_t id) {
            return ledger.apply(Begin{id});
        }
        void finish(std::uint64_t id) {
            ledger.apply(Finish{id});
        }
        bool drained() const {
            return ledger.query(Drained{});
        }
        Context(OwnedService service, flux_foundry::lite_ptr<SubscriptionAccess> policy)
            : inner(transfer::move(service)), access(transfer::move(policy)) {}
    };
    LanePin<Context> context_;
    template <class R>
    inline static const auto flow =
        flux_foundry::make_blueprint<lane::Invocation<R>, portal::async_error>() |
        ff_static::await_inline<portal::ff::invocation_awaitable<lane::Invocation<R>>>() |
        flux_foundry::end();
    template <class R, class Handler>
    static void invoke(lane::Invocation<R> operation, Handler handler) {
        static_assert(std::is_nothrow_copy_constructible_v<Handler>,
                      "access receiver must carry only value tickets and context pins");
        struct Receiver {
            using value_type = flux_foundry::result_t<R, portal::async_error>;
            Handler handler;
            void emplace(value_type result) noexcept {
                handler(transfer::move(result));
            }
        };
        auto runner =
            flux_foundry::make_fast_runner_view(flow<R>, Receiver{transfer::move(handler)});
        runner(transfer::move(operation));
    }
    template <class R, class Token>
    static void forward(flux_foundry::result_t<R, portal::async_error> value, Token done,
                        Extent extent) noexcept {
        if (value.has_value())
            done.finish(portal::async_result<R>(transfer::move(value).value()));
        else
            done.finish(portal::async_result<R>(R(shapes::failure(
                FailureKind::unavailable, extent, "native model access invocation refused"))));
    }
    lane::Invocation<GenerateResult> authorize(Generate command) {
        return lane::Invocation<GenerateResult>::bind(
            context_,
            assembly::PendingCommand{
                transfer::move(command),
                [](Generate command, LanePin<Context> ctx, auto done) noexcept {
                    if (command.authorization) {
                        done.finish(
                            portal::async_result<GenerateResult>(GenerateResult(access_failure(
                                "unbound_authorization", FailureKind::invalid_request))));
                        return portal::async_submission::accept();
                    }
                    auto staged = ctx->stage(transfer::move(command));
                    if (!std::holds_alternative<Context::Ticket>(staged)) {
                        done.finish(
                            portal::async_result<GenerateResult>(GenerateResult(access_failure(
                                "access_continuation_exhausted", FailureKind::unavailable))));
                        return portal::async_submission::accept();
                    }
                    invoke(ctx->access->exchange(AccessIntent::authorize),
                           [owner = ctx, ticket = std::get<Context::Ticket>(staged),
                            done = transfer::move(done)](
                               flux_foundry::result_t<AccessReply, portal::async_error>
                                   value) noexcept {
                               auto command = owner->template take<Generate>(ticket);
                               if (!value.has_value()) {
                                   done.finish(portal::async_result<GenerateResult>(
                                       GenerateResult(access_failure("secret_store_unavailable",
                                                                     FailureKind::unavailable))));
                                   return;
                               }
                               auto result = transfer::move(value).value();
                               if (std::holds_alternative<Failure>(result)) {
                                   done.finish(portal::async_result<GenerateResult>(
                                       GenerateResult(std::get<Failure>(transfer::move(result)))));
                                   return;
                               }
                               auto* granted = std::get_if<AccessAuthorization>(&result);
                               if (!granted) {
                                   done.finish(portal::async_result<GenerateResult>(
                                       GenerateResult(access_failure("invalid_access_receipt",
                                                                     FailureKind::protocol))));
                                   return;
                               }
                               command.authorization.emplace(
                                   std::get<AccessAuthorization>(transfer::move(result)));
                               invoke(
                                   owner->inner->generate(transfer::move(command)),
                                   [owner, done](
                                       flux_foundry::result_t<GenerateResult, portal::async_error>
                                           result) noexcept {
                                       forward(transfer::move(result), done, Extent::not_submitted);
                                   });
                           });
                    return portal::async_submission::accept();
                }});
    }
    lane::Invocation<Observation> observe(Next command) {
        return lane::Invocation<Observation>::bind(context_, [command](LanePin<Context> ctx,
                                                                       auto done) noexcept {
            if (ctx->pending(command.id.value)) {
                done.finish(portal::async_result<Observation>(
                    Observation(shapes::failure(FailureKind::unavailable, Extent::unknown,
                                                "access failure settlement pending"))));
                return portal::async_submission::accept();
            }
            invoke(ctx->inner->next(command),
                   [owner = ctx, id = command.id.value, done = transfer::move(done)](
                       flux_foundry::result_t<Observation, portal::async_error> value) noexcept {
                       if (!value.has_value()) {
                           auto failure = classify_generation_failure(
                               shapes::failure(FailureKind::unavailable, Extent::unknown,
                                               "native model pull refused"));
                           done.finish(portal::async_result<Observation>(
                               Observation(transfer::move(failure))));
                           return;
                       }
                       auto result = transfer::move(value).value();
                       auto* failed = std::get_if<Failure>(&result);
                       if (!failed) {
                           done.finish(portal::async_result<Observation>(transfer::move(result)));
                           return;
                       }
                       auto failure =
                           classify_generation_failure(std::get<Failure>(transfer::move(result)));
                       if (!failure.access || failure.access->code != quota_code) {
                           done.finish(portal::async_result<Observation>(
                               Observation(transfer::move(failure))));
                           return;
                       }
                       if (!owner->begin(id)) {
                           done.finish(portal::async_result<Observation>(
                               Observation(shapes::failure(FailureKind::protocol, Extent::submitted,
                                                           "duplicate quota settlement"))));
                           return;
                       }
                       auto staged = owner->stage(transfer::move(failure));
                       if (auto* rejected = std::get_if<Failure>(&staged)) {
                           rejected->access->pause = AccessPauseReceipt::failed;
                           rejected->diagnostic.assign(
                               "subscription usage pause continuation exhausted");
                           owner->finish(id);
                           done.finish(portal::async_result<Observation>(
                               Observation(std::get<Failure>(transfer::move(staged)))));
                           return;
                       }
                       invoke(
                           owner->access->exchange(AccessIntent::pause),
                           [owner, id, ticket = std::get<Context::Ticket>(staged),
                            done](flux_foundry::result_t<AccessReply, portal::async_error>
                                      paused) noexcept {
                               auto failure = owner->template take<Failure>(ticket);
                               bool persisted = false;
                               if (paused.has_value()) {
                                   auto changed = std::get_if<AccessChanged>(&paused.value());
                                   persisted = changed && changed->changed;
                               }
                               failure.access->pause = persisted ? AccessPauseReceipt::persisted
                                                                 : AccessPauseReceipt::failed;
                               if (!persisted)
                                   failure.diagnostic.assign(
                                       "subscription usage pause could not be durably persisted");
                               owner->finish(id);
                               done.finish(portal::async_result<Observation>(
                                   Observation(transfer::move(failure))));
                           });
                   });
            return portal::async_submission::accept();
        });
    }
    template <class R, class A>
    lane::Invocation<R> route(A command, lane::Invocation<R> (Service::*method)(A)) {
        if constexpr (std::is_same_v<A, Generate>)
            return authorize(transfer::move(command));
        else if constexpr (std::is_same_v<A, Next>)
            return observe(transfer::move(command));
        else if constexpr (std::is_same_v<A, Close> || std::is_same_v<A, Cancel>) {
            // Check at invocation start, not at preparation: a lower terminal
            // may have joined and started its durable quota effect in between.
            return lane::Invocation<R>::bind(
                context_, [command = transfer::move(command), method](LanePin<Context> ctx,
                                                                      auto done) noexcept {
                    if (ctx->pending(command.id.value)) {
                        if constexpr (std::is_same_v<A, Cancel>)
                            done.finish(portal::async_result<R>(R(CancelSignalled{})));
                        else
                            done.finish(portal::async_result<R>(
                                R(shapes::failure(FailureKind::unavailable, Extent::unknown,
                                                  "access failure settlement pending"))));
                        return portal::async_submission::accept();
                    }
                    invoke(((*ctx->inner).*method)(command),
                           [owner = ctx, done = transfer::move(done)](
                               flux_foundry::result_t<R, portal::async_error> result) noexcept {
                               forward(transfer::move(result), done, Extent::unknown);
                           });
                    return portal::async_submission::accept();
                });
        } else
            return ((*context_->inner).*method)(transfer::move(command));
    }

  public:
    AccessService(OwnedService inner, flux_foundry::lite_ptr<SubscriptionAccess> access)
        : context_(LanePin<Context>::make(transfer::move(inner), transfer::move(access))) {}
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    lane::Invocation<Result> Name(Argument command) {                                              \
        return route(transfer::move(command), &Service::Name);                                     \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    bool quiescent() const noexcept {
        return context_->drained() && context_->inner->quiescent();
    }
};
inline void destroy_access_service(Service* service) noexcept {
    Service::destroy(service);
}
}
