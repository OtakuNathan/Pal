#pragma once
#include <exception>
#define SM_DEF "lane_credits.inc"
#include <jacquard/atomic_machine.hpp>
namespace pal::native_v1::detail {
// Credits are resources, never ticket identities. An owner sets its limit
// once, before publishing its lane, and joins all producers before close.
template <std::size_t Limit> class LaneCredits {
    using Protocol = jacquard::LaneCredits;
    static_assert(Limit <= Protocol::kPayloadMask);
    Protocol::Machine count_;
    const std::size_t capacity_;

  public:
    LaneCredits() noexcept : LaneCredits(Limit) {}
    explicit LaneCredits(std::size_t capacity) noexcept : count_(capacity), capacity_(capacity) {
        if (capacity > Limit)
            std::terminate();
    }
    [[nodiscard]] bool acquire() noexcept {
        return bool(count_.Acquire());
    }
    void release() noexcept {
        auto returned = count_.Return();
        if (!returned || returned.payload > capacity_)
            std::terminate();
    }
    [[nodiscard]] std::size_t used() const noexcept {
        return capacity_ - count_.payload();
    }
    [[nodiscard]] std::size_t acquire_up_to(std::size_t requested) noexcept {
        std::size_t taken = 0;
        while (taken < requested && acquire())
            ++taken;
        return taken;
    }
    void release(std::size_t count) noexcept {
        while (count) {
            release();
            --count;
        }
    }
    [[nodiscard]] bool idle() const noexcept {
        return count_.payload() == capacity_;
    }
    ~LaneCredits() {
        if (!count_.Close())
            std::terminate();
    }
};
}
