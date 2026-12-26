#pragma once
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/swap.hpp>
#else
#include <utility>
#endif
namespace pal::native_v1::transfer {
#ifdef PAL_LIMITED_CPP
using ::lcpp::swap;
#else
using ::std::swap;
#endif
}
