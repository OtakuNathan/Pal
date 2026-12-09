#pragma once
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap {
enum class LanguageLoadCode { descriptor, invalid_registry, bundle, allocation };
using LanguageLoad = std::variant<ExternalChannelFactory, LanguageLoadCode>;
// Explicit operator-supplied local physical provider registry. The image
// path is fixed by the actual Native bundle; the registry cannot supply it.
LanguageLoad load_physical_language_registry(std::string descriptor) noexcept;
}
