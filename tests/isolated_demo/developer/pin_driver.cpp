#include "pin_fixture.hpp"
#include "pal_native/host_pin.hpp"
#include "pal_native/ir_ref.hpp"

// This translation unit deliberately never sees Payload or Response defined.
int main() {
    using namespace pin_fixture;
    using namespace pal::native_v1;
    Counter count(flux_foundry::in_place, 0);
    if (Pin{}.get() || ir::ResponseRef{}.get())
        return 1;
    {
        auto pin = create(count);
        if (!pin || pin.use_count() != 1)
            return 2;
        {
            auto copy = pin;
            auto moved = transfer::move(copy);
            if (!(pin == moved) || pin.get() != moved.get())
                return 3;
            if (moved.use_count() != 2)
                return 7;
        }
        if (pin.use_count() != 1 || *count)
            return 4;
    }
    if (*count != 1)
        return 5;
    auto immutable = model::HostPin<int>::make(7);
    static_assert(std::is_same_v<decltype(immutable.get()), int const*>);
    return *immutable.get() == 7 ? 0 : 6;
}
