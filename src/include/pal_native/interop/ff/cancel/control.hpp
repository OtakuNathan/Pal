#pragma once
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif
namespace pal::native_v1::interop::cancel {
namespace ff = flux_foundry;
namespace detail {
// Reserve FF's published control-block size explicitly. Its general lite_ptr
// constructor throws on allocator refusal in exception-enabled images; this
// single-use allocator always supplies the already-reserved block instead.
struct ReservedControl {
    std::byte* block;
    void* allocate(std::size_t, std::size_t) const noexcept {
        return block;
    }
    void deallocate(void* value) const noexcept {
        ff::aligned_free(value);
    }
};
using Control =
    decltype(ff::make_lite_ptr_with_allocator<ff::flow_controller>(ReservedControl{nullptr}));
inline Control make() noexcept {
    static_assert(std::is_nothrow_default_constructible_v<ff::flow_controller>);
    auto* block = static_cast<std::byte*>(ff::aligned_alloc(Control::required_allocation_align(),
                                                            Control::required_allocation_size()));
    if (!block)
        return {};
    return ff::make_lite_ptr_with_allocator<ff::flow_controller>(ReservedControl{block});
}
}
// This is the exact delegate protocol FF calls. Bind the argument,
// handler and final release together, never exposing its erased parameter
// to the operation or completing it before the physical join.
template <class Base, class Operation> struct Binding final : Base {
    Operation* operation;
    void provide_cancel_handler(ff::detail::flow_async_cancel_handler_t* handler,
                                ff::detail::flow_async_notify_handler_dropped_t* dropped,
                                ff::detail::flow_async_cancel_param_t* parameter) noexcept {
        operation->retain();
        *parameter = operation;
        *handler = [](void* value, ff::cancel_kind) noexcept {
            static_cast<Operation*>(value)->cancel();
        };
        *dropped = [](void* value) noexcept { static_cast<Operation*>(value)->release(); };
    }
};
using detail::Control;
using detail::make;
}
