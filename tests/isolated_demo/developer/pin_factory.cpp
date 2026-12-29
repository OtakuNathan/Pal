#include "pin_fixture.hpp"

namespace pin_fixture {
struct Payload {
    Counter retired;
    explicit Payload(Counter count) noexcept : retired(pal::native_v1::transfer::move(count)) {}
    Payload(Payload const&) = delete;
    ~Payload() noexcept {
        ++*retired;
    }
};
Pin create(Counter count) noexcept {
    return Pin::make(pal::native_v1::transfer::move(count));
}
}
