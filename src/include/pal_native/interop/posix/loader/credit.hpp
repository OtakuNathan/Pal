#pragma once
#include <cstdio>
#include <dlfcn.h>
#include <type_traits>
#include <utility>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif

namespace pal::native_v1::interop {
// A dlopen credit (including RTLD_NOLOAD), with no raw handle accessor.
// The caller owns quiescence, ABI checks and the lifetime of any bound code.
class Library final {
    void* handle_{};

  public:
    Library() noexcept = default;
    Library(char const* path, int flags) noexcept : handle_(::dlopen(path, flags)) {}
    Library(Library const&) = delete;
    Library& operator=(Library const&) = delete;
    Library(Library&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Library& operator=(Library&&) = delete;
    ~Library() noexcept {
        if (!close())
            std::fputs("Pal: dynamic image close failed\n", stderr);
    }
    explicit operator bool() const noexcept {
        return handle_ != nullptr;
    }
    [[nodiscard]] bool open(char const* path, int flags) noexcept {
        if (handle_)
            return false;
        handle_ = ::dlopen(path, flags);
        return handle_ != nullptr;
    }
    [[nodiscard]] bool same_image(Library const* other) const noexcept {
        return handle_ && other && handle_ == other->handle_;
    }
    // A failed close is reported once. Never retry an uncertain release.
    [[nodiscard]] bool close() noexcept {
        return !handle_ || ::dlclose(std::exchange(handle_, nullptr)) == 0;
    }
    // Only for an unjoined or malformed module whose code must stay mapped.
    void quarantine() noexcept {
        handle_ = nullptr;
    }
    // POSIX specifies this conversion. Null cannot select RTLD_DEFAULT.
    template <class Entry>
        requires std::is_function_v<std::remove_pointer_t<Entry>>
    [[nodiscard]] Entry entry(char const* name) const noexcept {
        if (!handle_)
            return nullptr;
#ifdef PAL_LIMITED_CPP
        return lcpp::unsafe_reinterpret_cast<Entry>(::dlsym(handle_, name));
#else
        return reinterpret_cast<Entry>(::dlsym(handle_, name));
#endif
    }
};
}
