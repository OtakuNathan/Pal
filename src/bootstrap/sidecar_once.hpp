#pragma once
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
        explicit Model(F f) : function(std::move(f)) {}
        void notify(T result) noexcept override {
            function(std::move(result));
        }
    };
    std::unique_ptr<Callable> body_;

  public:
    Once() = default;
    template <class F>
        requires std::is_invocable_v<F&, T>
    Once(F f) : body_(std::make_unique<Model<F>>(std::move(f))) {}
    Once(Once const&) = delete;
    Once& operator=(Once const&) = delete;
    Once(Once&&) = default;
    Once& operator=(Once&&) = default;
    explicit operator bool() const noexcept {
        return bool(body_);
    }
    void operator()(T result) noexcept {
        auto task = std::move(body_);
        if (task)
            task->notify(std::move(result));
    }
};
}
