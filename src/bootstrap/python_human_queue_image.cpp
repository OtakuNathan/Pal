#include "../include/pal_native/transfer.hpp"
#include "python_human_queue.hpp"
namespace b = pal::native_v1::bootstrap;
namespace {
pal::native_v1::port::Owner<b::LanguagePortFactory>
make(b::LanguageRuntimeOptions options) noexcept {
    return b::make_python_language_ports(pal::native_v1::transfer::move(options));
}
constexpr b::PhysicalLanguageImage image{b::physical_language_abi, sizeof(b::PhysicalLanguageImage),
                                         make};
}
extern "C" __attribute__((visibility("default"))) b::PhysicalLanguageImage const*
pal_native_physical_language_v1() noexcept {
    return &image;
}
