#pragma once
#include <pal_native/loop_inbox.hpp>
#include <pal_native/model_registry.hpp>
#include <portal/extensions/flux_foundry/async.h>
#include <cstdlib>
#include <uv.h>
namespace model_fixture {
namespace native = pal::native_v1;
inline auto make_pool(uv_loop_t* loop, unsigned capacity) {
    auto created =
        native::http::Pool::create(loop, capacity, {}, native::http::ProxyPolicy::direct);
    if (!created)
        std::abort();
    return native::transfer::move(created).pool;
}
template <class R> class Pending final {
    using Result = flux_foundry::result_t<R, portal::async_error>;
    struct Reply {
        Result result;
    };
    native::LoopInbox<Reply> inbox_;

  public:
    void start(native::model::BoundInvocation<R> call) {
        portal::ff::start_invocation(native::transfer::move(call),
                                     [route = inbox_.route()](Result result) noexcept {
                                         route->send({native::transfer::move(result)});
                                     });
    }
    bool ready() const noexcept {
        return inbox_.ready();
    }
    Result take() {
        if (!ready())
            std::abort();
        return inbox_.take().value().result;
    }
    Result wait(uv_loop_t* loop) {
        while (!ready()) {
            if (!uv_run(loop, UV_RUN_ONCE) && !ready())
                std::abort();
        }
        return take();
    }
};
template <class R> R run(uv_loop_t* loop, native::model::BoundInvocation<R> call) {
    Pending<R> p;
    p.start(native::transfer::move(call));
    auto result = p.wait(loop);
    if (!result.has_value())
        std::abort();
    return native::transfer::move(result).value();
}
}
