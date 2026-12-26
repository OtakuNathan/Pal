#pragma once
// Select the SDK primitive directly, without a forwarding wrapper. Unchecked
// builds retain the standard library and have no dependency on the Clang SDK.
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/move.hpp>
#else
#include <utility>
#endif

namespace pal::native_v1::transfer {
#ifdef PAL_LIMITED_CPP
using ::lcpp::move;
#else
using ::std::move;
#endif
}
