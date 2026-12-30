#pragma once
#include "pal_native/model_types.hpp"
#include "pal_native/storage/owner.hpp"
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
// A shape or access decorator binds one immutable table in its own image.
// The registry pins the image through the final call and destruction. Only
// the private Box participates in dispatch. Implementations need no base.
class Service {
    struct Operations {
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    lane::Invocation<Result> (*Name)(Service*, Argument);
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
        bool (*quiescent)(Service const*) noexcept;
        void (*destroy)(Service*) noexcept;
    };
    template <class Impl> struct Box;
    Operations const* const ops_;
    explicit Service(Operations const* ops) noexcept : ops_(ops) {}
    ~Service() = default;

  public:
    Service(Service const&) = delete;
    Service& operator=(Service const&) = delete;
    template <class Impl, class... Args> static Service* create(Args... args) noexcept {
        return storage::try_owner<Box<Impl>>(transfer::move(args)...).release();
    }
    static void destroy(Service* service) noexcept {
        if (service)
            service->ops_->destroy(service);
    }
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    lane::Invocation<Result> Name(Argument arg) {                                                  \
        return ops_->Name(this, transfer::move(arg));                                              \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    bool quiescent() const noexcept {
        return ops_->quiescent(this);
    }
};

template <class Impl> struct Service::Box final : Service {
    Impl target;
    static constexpr Operations table{
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    [](Service* self, Argument arg) -> lane::Invocation<Result> {                                  \
        constexpr auto method =                                                                    \
            static_cast<lane::Invocation<Result> (Impl::*)(Argument)>(&Impl::Name);                \
        return (static_cast<Box*>(self)->target.*method)(transfer::move(arg));                     \
    },
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
        [](Service const* self) noexcept -> bool {
            static_assert(noexcept(static_cast<Box const*>(self)->target.quiescent()));
            return static_cast<Box const*>(self)->target.quiescent();
        },
        [](Service* self) noexcept { std::unique_ptr<Box> retired(static_cast<Box*>(self)); }};
    template <class... Args>
    explicit Box(Args... args) : Service(&table), target(transfer::move(args)...) {}
};

template <class Backend> class ServiceAdapter final {
    using Context = typename Backend::context;
    using Pin = flux_foundry::lite_ptr<Context>;
    Pin context_;

    template <class A> struct Submission {
        std::optional<A> command;
        auto operator()(Pin pin, auto done) noexcept {
            return pin->execute(*std::exchange(command, std::nullopt), transfer::move(done));
        }
    };
    template <class R, class A> lane::Invocation<R> prepare(A arg) {
        using Contract = portal::free_callable<R(A)>;
        auto command = portal::async_capture<A>::capture(transfer::move(arg));
        auto call = lane::Invocation<R>::bind(context_, Submission<A>{transfer::move(command)});
        return portal::async_detail::checked_projection<false, Contract>(transfer::move(call));
    }

  public:
    explicit ServiceAdapter(Pin pin) : context_(transfer::move(pin)) {}
#include "pal_native/model_import.inc"
    bool quiescent() const noexcept {
        return context_->quiescent();
    }
};

// Invocation::Completion can cross the image boundary. Changing its shared
// delivery slot layout requires a new module ABI even if the .def is stable.
inline constexpr std::uint32_t module_revision = 111;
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
