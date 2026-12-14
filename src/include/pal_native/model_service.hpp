#pragma once
#include "pal_native/model_types.hpp"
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
#define PORTAL_IMPORT_DEF "pal_native/model_import.inc"
#include <portal/import.h>
#undef PORTAL_IMPORT_DEF

namespace pal::native_v1::model {
// The .so exports a typed service adapter. Erasure is Portal's own invocation
// machinery, not a runtime JSON method/tag dispatcher. The vtable is only the
// narrow native image ABI and is generated from the very same method table.
struct Service {
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    virtual portal::invocation<Result> Name(Argument) = 0;
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    virtual bool quiescent() const noexcept = 0;
    virtual ~Service() = default;
};

template <class Backend> class ServiceAdapter final : public Service {
    using Context = typename Backend::context;
    using Delegate = portal::pal_model_service<Context>;
    using Object = typename Delegate::object_t;
    using View = decltype(portal::bind_erased_async<portal::pal_model_service>(
        std::declval<std::shared_ptr<Context>>(), std::declval<Object>()));
    std::shared_ptr<Context> context_;
    View view_;

  public:
    ServiceAdapter(std::shared_ptr<Context> context, Object object)
        : context_(std::move(context)),
          view_(portal::bind_erased_async<portal::pal_model_service>(context_, std::move(object))) {
    }
#define PAL_MODEL_RPC(Name, Result, Argument, Mode)                                                \
    portal::invocation<Result> Name(Argument arg) override {                                       \
        return view_.Name(std::move(arg));                                                         \
    }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
    bool quiescent() const noexcept override {
        return context_->quiescent();
    }
};

// JSON/Portal exception policy is part of the dynamic-image contract.
#if defined(JSON_NOEXCEPTION)
inline constexpr std::uint32_t module_abi =
    101 | (1u << 16) | (LSE_ACCESS_CHECKING ? (1u << 17) : 0u);
#else
inline constexpr std::uint32_t module_abi = 101 | (LSE_ACCESS_CHECKING ? (1u << 17) : 0u);
#endif
struct ModuleV1 {
    std::uint32_t version;
    std::size_t size;
    char const* shape_id;
    Service* (*create)(EndpointConfig const&, IoPorts) noexcept;
    void (*destroy)(Service*) noexcept;
};
using ModuleEntry = ModuleV1 const* (*)() noexcept;
}
