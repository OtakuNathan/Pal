#pragma once
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap {
std::unique_ptr<LanguagePortFactory> make_sidecar_ports(LanguageRuntimeOptions runtime, std::string root) noexcept;
[[nodiscard]] inline std::unique_ptr<LanguagePortFactory> make_sidecar_ports(LanguageRuntimeOptions runtime) noexcept {
  return make_sidecar_ports(transfer::move(runtime), {});
}

}
