#pragma once
#include <lease/lease.hpp>
#include "port_methods.hpp"
namespace pal::native_v1 {
// A stable in-owner slot. Only the common layout carries the dispatch
// table. The private tail keeps a typed link to its enclosing owner.
// Neither address may move before the resident joins and returns its grant.
template <class Port, class Owner> class ResidentSlot final : public Port {
    Owner* const owner_;
    static auto table() noexcept {
        static constexpr auto ops = Port::template bind<ResidentSlot>();
        return &ops;
    }
    friend Port;
    friend class port::Methods<Port, Owner, ResidentSlot>;
    using Target = Owner;
    template <auto Fn> static consteval auto method() {
        return port::Methods<Port, Owner, ResidentSlot>::template method<Fn>();
    }
    static Owner* get(Port* slot) noexcept {
        return static_cast<ResidentSlot*>(slot)->owner_;
    }
    static Owner const* get(Port const* slot) noexcept {
        return static_cast<ResidentSlot const*>(slot)->owner_;
    }

  public:
    explicit ResidentSlot(Owner* owner) noexcept : Port(table()), owner_(owner) {}
    ResidentSlot(ResidentSlot const&) = delete;
    ResidentSlot& operator=(ResidentSlot const&) = delete;
};
}
