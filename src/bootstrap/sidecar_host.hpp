#pragma once
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap {
ChannelValidation channel_validation(std::string root, LanguageRuntimeOptions runtime);
port::Owner<LanguagePortFactory> make_sidecar_ports(LanguageRuntimeOptions runtime, std::string root) noexcept;
[[nodiscard]] inline port::Owner<LanguagePortFactory> make_sidecar_ports(LanguageRuntimeOptions runtime) noexcept {
  return make_sidecar_ports(transfer::move(runtime), {});
}

}
