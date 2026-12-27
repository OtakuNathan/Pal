#pragma once
#include <sys/mman.h>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif
namespace pal::native_v1::posix {
// POSIX defines MAP_FAILED as (void*)-1. It is an error sentinel, never storage.
inline void* failed_mapping() noexcept {
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<void*>(-1);
#else
    return MAP_FAILED;
#endif
}
}
