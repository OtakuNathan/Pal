#pragma once
#include "pal_native/static_flow.hpp"
namespace pal::native_v1::model::assembly {
// The bound command survives admission and is consumed at invocation.
// FF's inplace owner retains the original move-only payload across adapters.
template <class Command, class Next> struct PendingCommand {
    flux_foundry::inplace_t<Command> pending;
    Next next;
    PendingCommand(Command command, Next continuation)
        : pending(transfer::move(command)), next(transfer::move(continuation)) {}
    auto operator()(auto... args) noexcept {
        return next(pending.steal(), transfer::move(args)...);
    }
};
}
