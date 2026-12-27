#pragma once
#include "pal_native/model_types.hpp"
#include "pal_native/lane_invocation.hpp"
#include <portal/async_import.h>

namespace portal {
// Generated imports capture owned command values. The prompt itself is a
// pinned immutable native batch, not a copied DOM per invocation.
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    template <> struct async_capture<Argument> {                                                   \
        static Argument capture(Argument value) noexcept {                                         \
            return value;                                                                          \
        }                                                                                          \
    };
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
}
namespace pal::native_v1::model {
// A single schema generates both the image vtable and its imports. Keep
// Portal capture/signature checks, then erase the owner-lane operation once.
// No provider names or JSON dispatch cross this boundary.
struct Service {
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    virtual lane::Invocation<Result> Name(Argument) = 0;
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    virtual bool quiescent() const noexcept = 0;
    virtual ~Service() = default;
};

template <class Backend> class ServiceAdapter final : public Service {
    using Context = typename Backend::context;
    using Pin = flux_foundry::lite_ptr<Context>;
    Pin context_;

    template <class R, class A> lane::Invocation<R> prepare(A arg) {
        using Contract = portal::free_callable<R(A)>;
        auto command = portal::async_capture<A>::capture(transfer::move(arg));
        auto call =
            lane::Invocation<R>::bind(context_, [value = std::optional<A>(transfer::move(command))](
                                                    Pin pin, auto done) mutable noexcept {
                return pin->execute(*std::exchange(value, std::nullopt), transfer::move(done));
            });
        return portal::async_detail::checked_projection<false, Contract>(transfer::move(call));
    }

  public:
    explicit ServiceAdapter(Pin pin) : context_(transfer::move(pin)) {}
#include "pal_native/model_import.inc"
    bool quiescent() const noexcept override {
        return context_->quiescent();
    }
};

// Invocation::Completion can cross the image boundary. Changing its shared
// delivery slot layout requires a new module ABI even if the .def is stable.
inline constexpr std::uint32_t module_revision = 109;
// JSON/Portal exception policy is part of the dynamic-image contract.
#if defined(JSON_NOEXCEPTION)
inline constexpr std::uint32_t module_abi =
    module_revision | (1u << 16) | (LSE_ACCESS_CHECKING ? (1u << 17) : 0u);
#else
inline constexpr std::uint32_t module_abi =
    module_revision | (LSE_ACCESS_CHECKING ? (1u << 17) : 0u);
#endif
struct ModuleV1 {
    std::uint32_t version;
    std::size_t size;
    char const* shape_id;
    Service* (*create)(EndpointConfig, IoPorts) noexcept;
    void (*destroy)(Service*) noexcept;
};
using ModuleEntry = ModuleV1 const* (*)() noexcept;
}
