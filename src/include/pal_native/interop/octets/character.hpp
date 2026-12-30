#pragma once

#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif

namespace pal::native_v1::interop {
// PCRE2-8 and OpenSSL consume a borrowed byte view for the duration of a synchronous call.
// unsigned char may inspect the representation of char without an alignment change.
inline const unsigned char* octets(const char* text) noexcept {
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<const unsigned char*>(text);
#else
    return reinterpret_cast<const unsigned char*>(text);
#endif
}
inline unsigned char* octets(char* text) noexcept {
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<unsigned char*>(text);
#else
    return reinterpret_cast<unsigned char*>(text);
#endif
}
}
