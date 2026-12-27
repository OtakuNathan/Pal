#pragma once
#include "transfer.hpp"
#include <iterator>

namespace pal::native_v1::transfer {
// A range-for over a temporary Drain owns the entire input until loop exit.
// Each iteration constructs its value in order. Early return also destroys
// the unconsumed tail. Use a normal view when the source must survive.
template <class Container> struct Drain {
    Container items;
    auto begin() {
        return std::make_move_iterator(items.begin());
    }
    auto end() {
        return std::make_move_iterator(items.end());
    }
};
}
