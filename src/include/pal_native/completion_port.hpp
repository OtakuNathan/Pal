#pragma once
#include "port.hpp"
#include <concepts>

namespace pal::native_v1::port {
// A terminal callback can own a move-only job. Destruction belongs to the
// concrete receiver even when a transport drops the callback before delivery.
template <class... Values> class Completion {
    struct Operations {
        void (*finish)(Completion*, Values...) noexcept;
        void (*destroy)(Completion*) noexcept;
    };
    Operations const* const ops_;
    explicit Completion(Operations const* ops) noexcept : ops_(ops) {}
    ~Completion() = default;
    template <class, class> friend class Instance;
    friend struct Release<Completion>;
    template <class Box> static consteval Operations bind() {
        return {[](Completion* self, Values... values) noexcept {
                    static_assert(requires {
                        {
                            Box::get(self)->finish(transfer::move(values)...)
                        } noexcept -> std::same_as<void>;
                    });
                    Box::get(self)->finish(transfer::move(values)...);
                },
                Box::destroy};
    }

  public:
    Completion(Completion const&) = delete;
    Completion& operator=(Completion const&) = delete;
    void finish(Values... values) noexcept {
        ops_->finish(this, transfer::move(values)...);
    }
};
}
