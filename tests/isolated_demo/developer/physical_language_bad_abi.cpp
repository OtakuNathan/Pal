// Match the actual dependency graph even though make must never run.
// Loading libpython alone can register thread-specific destructors.
#include <Python.h>
#include <cstdint>
namespace {
struct Header {
    std::uint32_t abi, size;
    void* make;
};
constexpr Header bad{999, sizeof(Header), nullptr};
}
extern "C" __attribute__((visibility("default"))) Header const*
pal_native_physical_language_v1() noexcept {
    return Py_IsInitialized() ? nullptr : &bad;
}
