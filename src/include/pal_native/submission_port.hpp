#pragma once
#include "port.hpp"
namespace pal::native_v1::port {
// start transfers a terminal reply capability to an asynchronous operation.
// The transport must be registered before its borrowed loop leaves scope.
template <class... Values> class Submission {
    struct Operations {
        void (*start)(Submission*, Values...) noexcept;
        void (*destroy)(Submission*) noexcept;
    };
    Operations const* const ops_;
    explicit Submission(Operations const* ops) noexcept : ops_(ops) {}
    ~Submission() = default;
    template <class, class> friend class Instance;
    friend struct Release<Submission>;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {Box::template method<&Impl::start>(), Box::destroy};
    }

  public:
    Submission(Submission const&) = delete;
    Submission& operator=(Submission const&) = delete;
    void start(Values... values) noexcept {
        ops_->start(this, transfer::move(values)...);
    }
};
}
