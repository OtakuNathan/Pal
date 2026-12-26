#pragma once
#include <dlfcn.h>
#include <type_traits>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif
namespace pal::native_v1::interop {
// POSIX specifies the function-address conversion for dlsym, not ISO C++.
// The caller checks the image identity, ABI and lifetime before dispatch.
template <class Entry>
  requires std::is_function_v<std::remove_pointer_t<Entry>>
Entry symbol(void* image, char const* name, Dl_info* source = nullptr) noexcept {
  auto* address = ::dlsym(image, name);
  if(!address || (source && !::dladdr(address, source))) return nullptr;
#ifdef PAL_LIMITED_CPP
  return lcpp::unsafe_reinterpret_cast<Entry>(address);
#else
  return reinterpret_cast<Entry>(address);
#endif
}
}
