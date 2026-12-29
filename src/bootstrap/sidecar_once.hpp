#pragma once
#include "pal_native/completion_port.hpp"
#include <memory>
#include <type_traits>
#include <utility>

namespace pal::native_v1::bootstrap::sidecar_host {
// Single-owner continuation for FF jobs and physical replies. It can carry
// a move-only delivery ticket. Consume before entering reentrant callbacks.
template <class T> class Once {
    using Callable = port::Completion<T>;
    template <class F> struct Model {
        F function;
        void finish(T value) noexcept {
            function(transfer::move(value));
        }
    };
    port::Owner<Callable> body_;
    explicit Once(port::Owner<Callable> task) noexcept : body_(transfer::move(task)) {}

  public:
    Once() = default;
    template <class F>
        requires requires(F fn, T arg) { fn(transfer::move(arg)); }
    explicit Once(F f) : body_(port::make<Callable, Model<F>>(transfer::move(f))) {}
    Once(Once const&) = delete;
    Once& operator=(Once const&) = delete;
    Once(Once&&) = default;
    Once& operator=(Once&&) = delete;
    [[nodiscard]] Once take() noexcept {
        return Once(std::exchange(body_, {}));
    }
    explicit operator bool() const noexcept {
        return bool(body_);
    }
    void operator()(T result) noexcept {
        auto task = std::exchange(body_, {});
        if (task)
            task->finish(transfer::move(result));
    }
};
}
