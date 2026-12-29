#pragma once
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap {
// An absent options value borrows an already initialized interpreter (test
// embedding only). The image path owns a lazy, exact-lane interpreter.
port::Owner<LanguagePortFactory>
    make_python_language_ports(std::optional<LanguageRuntimeOptions>) noexcept;
}
