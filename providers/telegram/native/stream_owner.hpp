#pragma once
#define SM_DEF "telegram_stream.inc"
#include <jacquard/machine.hpp>
namespace tg {
struct Stream final : jacquard::TelegramStream::Machine<Stream> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Stream&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    bool closed() const {
        return state() == State::Closed;
    }
};
static_assert(Stream::validate_rulebook());
} // namespace tg
