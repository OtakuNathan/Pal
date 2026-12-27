#pragma once
#include "../include/pal_native/transfer.hpp"
#include <memory>
#include <type_traits>
#include <utility>

namespace pal::native_v1::bootstrap::sidecar_host {
// Single-owner continuation for FF jobs and physical replies. It can carry
// a move-only delivery ticket. Consume before entering reentrant callbacks.
template <class T> class Once {
    struct Callable {
        virtual void notify(T) noexcept = 0;
        virtual ~Callable() = default;
    };
    template <class F> struct Model final : Callable {
        F function;
        explicit Model(F f) : function(transfer::move(f)) {}
        void notify(T result) noexcept override {
            function(transfer::move(result));
        }
    };
    std::unique_ptr<Callable> body_;
    explicit Once(std::unique_ptr<Callable> task) noexcept : body_(transfer::move(task)) {}

  public:
    Once() = default;
    template <class F>
        requires requires(F fn, T arg) { fn(transfer::move(arg)); }
    explicit Once(F f) : body_(std::make_unique<Model<F>>(transfer::move(f))) {}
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
            task->notify(transfer::move(result));
    }
};
}
