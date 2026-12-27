#pragma once
#include "transfer.hpp"
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif
#include <concepts>
#include <memory>
namespace pal::native_v1::model {
// A model image owns a pin on a resident service, never the event loop.
// Only the typed interface crosses the image boundary. Calls are confined
// to the owning FF lane, and asynchronous submissions retain their own
// receipt until completion. A detached port grants no new admission.
template <class Service> class IoPort {
    struct Target {
        virtual Service* get() const noexcept = 0;
        virtual ~Target() noexcept = default;
    };
    template <class Implementation> struct Binding final : Target {
        flux_foundry::lite_ptr<Implementation> owner;
        explicit Binding(flux_foundry::lite_ptr<Implementation> impl)
            : owner(transfer::move(impl)) {}
        Service* get() const noexcept override {
            return owner.get();
        }
    };
    flux_foundry::lite_ptr<std::unique_ptr<Target const> const> target_;

  public:
    IoPort() noexcept = default;
    template <class Implementation>
        requires std::derived_from<Implementation, Service>
    explicit IoPort(flux_foundry::lite_ptr<Implementation> impl)
        : target_(flux_foundry::in_place,
                  std::make_unique<Binding<Implementation>>(transfer::move(impl))) {}
    explicit operator bool() const noexcept {
        return get() != nullptr;
    }
    Service* get() const noexcept {
        return target_ ? (*target_)->get() : nullptr;
    }
    Service* operator->() const noexcept {
        return get();
    }
};
}
