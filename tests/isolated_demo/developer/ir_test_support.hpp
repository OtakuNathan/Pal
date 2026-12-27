#pragma once
#include "pal_native/prompt_ir.hpp"
#include "pal_native/transfer.hpp"
#include <cstdlib>
#include <iostream>
namespace ir_test {
// Only for fixtures expected to be valid. An unexpected error fails the
// test process, never manufactures a value. Invalid fixtures inspect Result.
template <class T> T take(pal::native_v1::ir::Result<T> result) {
    if (auto* error = std::get_if<pal::native_v1::ir::Error>(&result)) {
        std::cerr << "unexpected fixture IR error: " << error->diagnostic << '\n';
        std::abort();
    }
    return std::get<0>(pal::native_v1::transfer::move(result));
}
}
