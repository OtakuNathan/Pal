// Rejected use: a Resident is a unique owner of one joined session.
// This file must NOT compile.
#include "pal_native/resident.hpp"

#include <utility>

using namespace pal::native_v1;

Resident duplicate(Resident const& original) {
    Resident copy{original};
    return copy;
}
