#pragma once
#include <type_traits>
#include <sys/mman.h>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif
namespace pal::native_v1::posix {
// POSIX defines MAP_FAILED as (void*)-1. It is an error sentinel, never storage.
template <class Byte>
    requires(std::is_same_v<Byte, char> || std::is_same_v<Byte, unsigned char>)
inline Byte* failed_mapping() noexcept {
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<Byte*>(-1);
#else
    return static_cast<Byte*>(MAP_FAILED);
#endif
}
}
