#pragma once
#include <sqlite3.h>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif

namespace pal::native_v1::sqlite {
// The SQLite ABI spells SQLITE_TRANSIENT as a destructor pointer with value
// -1. It tells bind to copy the bytes before returning. It is never called.
inline sqlite3_destructor_type copy_on_bind() noexcept {
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<sqlite3_destructor_type>(-1);
#else
    return SQLITE_TRANSIENT;
#endif
}
}
