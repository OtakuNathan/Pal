#pragma once
#include <exception>
#include "jacquard/core.hpp"

namespace pal::native_v1::transport_detail {
template <class Derived, class Definition>
struct BridgeMachine : Definition::template Machine<Derived> {
    using Base = typename Definition::template Machine<Derived>;
    using State = typename Base::State;
    using Event = typename Base::Event;
    struct Rulebook {
        template <State F, Event E, State T>
        constexpr bool operator()(typename Base::template trans_t<F, E, T>,
                                  Derived&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rulebook, jacquard::allow_all, jacquard::ignore_illegal>;
    template <Event E> void advance() noexcept {
        if (!static_cast<Derived&>(*this).template dispatch<E>())
            std::terminate();
    }
};
}
