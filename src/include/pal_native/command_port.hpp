#pragma once
#include "port.hpp"
namespace pal::native_v1::port {
// Invoke a single capability from the image that issued it. The method,
// result type, exception guarantee and destructor are bound together.
template <class Result, class... Values> class Command {
    struct Operations {
        Result (*invoke)(Command*, Values...) noexcept;
        void (*destroy)(Command*) noexcept;
    };
    Operations const* const ops_;
    explicit Command(Operations const* ops) noexcept : ops_(ops) {}
    ~Command() = default;
    template <class, class> friend class Instance;
    friend struct Release<Command>;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {Box::template method<&Impl::invoke>(), Box::destroy};
    }

  public:
    Command(Command const&) = delete;
    Command& operator=(Command const&) = delete;
    Result invoke(Values... values) noexcept {
        return ops_->invoke(this, transfer::move(values)...);
    }
};
}
