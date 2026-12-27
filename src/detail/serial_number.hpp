#pragma once
#include <cstdint>
#include <limits>
#include <optional>
#define SM_DEF "serial_number.inc"
#include <jacquard/atomic_machine.hpp>
namespace pal::native_v1::detail {
// Unique nonzero identities. The maximum value is reserved for exhaustion,
// just like the previous host counter. No producer can reuse an old identity.
class SerialNumber {
    using Protocol = jacquard::SerialNumber;
    static_assert(Protocol::kPayloadMask == std::numeric_limits<std::uint64_t>::max() / 2);
    Protocol::Machine sequence_;

  public:
    [[nodiscard]] std::optional<std::uint64_t> next() noexcept {
        for (;;) {
            auto odd = sequence_.NextOdd();
            if (odd) {
                if (odd.payload == Protocol::kPayloadMask)
                    return {};
                return 2 * odd.payload + 1;
            }
            auto even = sequence_.NextEven();
            if (even)
                return 2 * even.payload;
            if (even.observed == Protocol::State::Odd && even.payload == Protocol::kPayloadMask)
                return {};
        }
    }
};
}
