#pragma once
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap {
enum class LanguageLoadCode { descriptor, invalid_registry, bundle, allocation };
using LanguageLoad = std::variant<LanguageComposition, LanguageLoadCode>;
// Explicit operator-supplied local physical provider registry. The image
// path is fixed by the actual Native bundle; the registry cannot supply it.
LanguageLoad load_physical_language_registry(std::string descriptor) noexcept;
using EmbeddingLanguageLoad = std::variant<std::unique_ptr<LanguagePortFactory>, LanguageLoadCode>;
// Fixed bundled image, fixed built-in provider; explicit interpreter/import root only.
EmbeddingLanguageLoad load_builtin_embedding_language(LanguageRuntimeOptions) noexcept;
}
