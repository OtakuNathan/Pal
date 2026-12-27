#pragma once
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif
namespace pal::native_v1::execution::file_cancellation {
namespace ff = flux_foundry;
enum class Kind : std::uint64_t { none, soft, hard };
// Reserve FF's published control-block size explicitly. Its general lite_ptr
// constructor throws on allocator refusal in exception-enabled images; this
// single-use allocator always supplies the already-reserved block instead.
struct ReservedControl {
    void* block;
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
    auto* block = ff::aligned_alloc(Control::required_allocation_align(),
                                    Control::required_allocation_size());
    if (!block)
        return {};
    return ff::make_lite_ptr_with_allocator<ff::flow_controller>(ReservedControl{block});
}
inline Kind kind(Control const* control) noexcept {
    if (!*control)
        return Kind::none;
    const auto state = (*control)->cancel_state();
    return state == ff::runner_cancel::hard   ? Kind::hard
           : state == ff::runner_cancel::soft ? Kind::soft
                                              : Kind::none;
}
}
