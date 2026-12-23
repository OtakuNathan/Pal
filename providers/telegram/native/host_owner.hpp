#pragma once
#define SM_DEF "telegram_host.inc"
#include <jacquard/machine.hpp>
namespace tg {
struct Host final : jacquard::TelegramHost::Machine<Host> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Host&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    bool checking() const {
        return state() == State::Checking;
    }
    bool draining() const {
        return state() == State::Draining;
    }
    bool closed() const {
        return state() == State::Closed;
    }
};
static_assert(Host::validate_rulebook());
} // namespace tg
