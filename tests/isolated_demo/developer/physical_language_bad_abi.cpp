// Match the actual dependency graph even though make must never run.
// Loading libpython alone can register thread-specific destructors.
#include <Python.h>
#include "physical_language_image.hpp"
#include <cstdlib>
namespace {
namespace b = pal::native_v1::bootstrap;
using Image = b::PhysicalLanguageImage;
pal::native_v1::port::Owner<b::LanguagePortFactory> forbidden(b::LanguageRuntimeOptions) noexcept {
    std::abort();
}
constexpr Image bad{999, sizeof(Image), forbidden};
}
extern "C" __attribute__((visibility("default"))) Image const*
pal_native_physical_language_v1() noexcept {
    return Py_IsInitialized() ? nullptr : &bad;
}
