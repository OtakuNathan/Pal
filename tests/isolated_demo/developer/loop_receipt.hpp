#pragma once
#include <pal_native/loop_commands.hpp>
#include <uv.h>
#include <cstdlib>
#if __has_include(<flux_foundry/memory/inplace_t.h>)
#include <flux_foundry/memory/inplace_t.h>
#else
#include <memory/inplace_t.h>
#endif

namespace fixture {
// Synchronous fixture boundary only. Never spin a second uv loop from
// production code. The receiver is a read lease valid through the join.
template <class T> class LoopReceipt final {
    flux_foundry::inplace_t<T> value_;
    pal::native_v1::LoopCommands<LoopReceipt> commands_{lease::access::make_rw(*this)};
    void receive(T value) noexcept {
        if (value_)
            std::abort();
        value_.emplace(pal::native_v1::transfer::move(value));
    }

  public:
    auto callback() const noexcept {
        return [target = commands_.port()](T value) noexcept {
            target->template call<&LoopReceipt::receive>(pal::native_v1::transfer::move(value));
        };
    }
    bool ready() const noexcept {
        return bool(value_);
    }
    T join(uv_loop_t* loop) {
        while (!ready())
            if (uv_run(loop, UV_RUN_ONCE) == 0 && !ready())
                std::abort();
        return value_.steal();
    }
};
}
