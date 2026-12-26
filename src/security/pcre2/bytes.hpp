#pragma once

#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif

namespace pal::native_v1::security {
// PCRE2-8 consumes a borrowed byte view for the duration of a synchronous call.
// unsigned char may inspect the representation of char without an alignment change.
inline const unsigned char* pcre_bytes(const char* text) noexcept {
#ifdef PAL_LIMITED_CPP
  return lcpp::unsafe_reinterpret_cast<const unsigned char*>(text);
#else
  return reinterpret_cast<const unsigned char*>(text);
#endif
}
}
