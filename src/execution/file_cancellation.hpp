#pragma once
#include "../include/pal_native/interop/ff/cancel/control.hpp"
namespace pal::native_v1::execution::file_cancellation {
namespace ff = flux_foundry;
enum class Kind : std::uint64_t { none, soft, hard };
using interop::cancel::Control;
using interop::cancel::make;
inline Kind kind(Control const* control) noexcept {
    if (!*control)
        return Kind::none;
    const auto state = (*control)->cancel_state();
    return state == ff::runner_cancel::hard   ? Kind::hard
           : state == ff::runner_cancel::soft ? Kind::soft
                                              : Kind::none;
}
}
