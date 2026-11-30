// Rejected use: a Resident needs its limits and borrowed edge/observer.
// This file must NOT compile.
#include "pal_native/resident.hpp"

using namespace pal::native_v1;

Resident detached() {
    Resident resident;
    return resident;
}
