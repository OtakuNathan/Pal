#pragma once
#include <exception>
#include "jacquard/core.hpp"

namespace pal::native_v1::transport_detail {
template <class Derived, class Definition>
struct BridgeMachine : Definition::template Machine<Derived> {
    using Base = typename Definition::template Machine<Derived>;
    using State = typename Base::State;
    using Event = typename Base::Event;
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    template <Event E> void advance() noexcept {
        if (!static_cast<Derived*>(this)->template dispatch<E>())
            std::terminate();
    }
};
}
