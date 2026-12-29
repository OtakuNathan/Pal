#pragma once
#include "transfer.hpp"
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif
#include <concepts>
#include <memory>
namespace pal::native_v1 {
// A model image owns a pin on a resident service, never the event loop.
// Only the typed interface crosses the image boundary. Calls are confined
// to the owning FF lane, and asynchronous submissions retain their own
// receipt until completion. A detached port grants no new admission.
template <class Service> class IoPort {
    // The immutable port points to a pinned implementation. The matching
    // destroy thunk stays callable even where Service is only forward declared.
    template <class Impl> class Binding final : public Service {
        flux_foundry::lite_ptr<Impl> owner_;
        static auto table() noexcept {
            static constexpr auto ops = Service::template bind<Binding>();
            return &ops;
        }
        friend Service;
        static Impl* get(Service* self) noexcept {
            return static_cast<Binding*>(self)->owner_.get();
        }

      public:
        explicit Binding(flux_foundry::lite_ptr<Impl> owner)
            : Service(table()), owner_(transfer::move(owner)) {}
    };
    struct Release {
        void (*release)(Service*) noexcept;
        void operator()(Service* self) const noexcept {
            release(self);
        }
    };
    using Target = std::unique_ptr<Service, Release>;
    flux_foundry::lite_ptr<Target const> target_;
    template <class Impl> static Target pin(flux_foundry::lite_ptr<Impl> impl) {
        using Slot = Binding<Impl>;
        Release release{
            [](Service* self) noexcept { std::unique_ptr<Slot> old(static_cast<Slot*>(self)); }};
        if (!impl)
            return Target(nullptr, release);
        return Target(std::make_unique<Slot>(transfer::move(impl)).release(), release);
    }

  public:
    IoPort() noexcept = default;
    template <class Impl>
    explicit IoPort(flux_foundry::lite_ptr<Impl> impl)
        : target_(flux_foundry::in_place, pin(transfer::move(impl))) {}
    explicit operator bool() const noexcept {
        return get() != nullptr;
    }
    Service* get() const noexcept {
        return target_ ? target_->get() : nullptr;
    }
    Service* operator->() const noexcept {
        return get();
    }
};
}
namespace pal::native_v1::model {
using ::pal::native_v1::IoPort;
}
