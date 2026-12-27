#pragma once
#include <dlfcn.h>
#include <type_traits>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif
namespace pal::native_v1::interop {
// dladdr locates the image of a loaded function. Do not dereference the
// function address as data or retain it past the lifetime of the image.
template <class Entry>
    requires std::is_function_v<std::remove_pointer_t<Entry>>
bool image_location(Entry entry, Dl_info* source) noexcept {
#ifdef PAL_LIMITED_CPP
    return ::dladdr(lcpp::unsafe_reinterpret_cast<void const*>(entry), source) != 0;
#else
    return ::dladdr(reinterpret_cast<void const*>(entry), source) != 0;
#endif
}
// POSIX specifies the function-address conversion for dlsym, not ISO C++.
// The caller checks the image identity, ABI and lifetime before dispatch.
template <class Entry>
    requires std::is_function_v<std::remove_pointer_t<Entry>>
Entry symbol(void* image, char const* name, Dl_info* source = nullptr) noexcept {
    auto* address = ::dlsym(image, name);
    if (!address || (source && !::dladdr(address, source)))
        return nullptr;
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<Entry>(address);
#else
    return reinterpret_cast<Entry>(address);
#endif
}
}
