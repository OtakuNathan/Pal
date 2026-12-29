#include <optional>
#include "pal_native/receiver_pin.hpp"

namespace {
using namespace pal::native_v1;
using Pin = transport_detail::ReceiverPin<int>;
struct Counts {
    int retained{};
    int released{};
    int delivered{};
};
struct Frame final : transport_detail::Receiver<int> {
    Counts counts;
    void retain() noexcept {
        ++counts.retained;
    }
    void release() noexcept {
        ++counts.released;
    }
    void resume(int value) noexcept {
        counts.delivered += value;
    }
};
struct Once final : transport_detail::Receiver<int> {
    Counts* counts;
    explicit Once(Counts* result) noexcept : counts(result) {}
    ~Once() noexcept {
        ++counts->released;
    }
    void resume(int value) noexcept {
        counts->delivered += value;
    }
};
}

int main() {
    Counts once;
    {
        auto original = Pin::own(std::make_unique<Once>(&once));
        auto copy = original.take();
        if (original || !copy)
            return 1;
        transfer::move(copy).resume(3);
        if (once.released != 1 || once.delivered != 3)
            return 2;
        auto refused = Pin::own(std::make_unique<Once>(&once));
        if (!refused)
            return 3;
    }
    if (once.released != 2 || once.delivered != 3)
        return 4;
    Frame frame;
    {
        auto a = Pin::retain_intrusive(&frame);
        auto b = Pin::retain_intrusive(&frame);
        if (!a || !b || frame.counts.retained != 2)
            return 5;
        transfer::move(a).resume(5);
        if (frame.counts.released != 1 || frame.counts.delivered != 5)
            return 6;
    }
    if (frame.counts.released != 2 || frame.counts.delivered != 5)
        return 7;
    bool detached = false;
    // Move out of the source slot before a callback re-enters the caller.
    std::optional<Pin> slot;
    slot.emplace(Pin::callback([source = &slot, result = &detached](int) noexcept {
        *result = !source->value();
        source->reset();
    }));
    if (!*slot)
        return 8;
    transfer::move(slot).value().resume(1);
    return detached ? 0 : 9;
}
