#pragma once
#include "dialogue_presentation.hpp"
#include "local_socket.hpp"
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap {
// The already implemented ordinary-human Native graph. This is a reusable
// native composition entry, not production admission of the extension graph.
// The diagnostic sink belongs to the caller and never enters model context.
enum class ResidentBootstrapCode { clean, startup_failed, close_failed, output_failed };
// Installed composition is a choice of declaration authority, not a
// consequence of supplying a Python language image. The optional physical
// factory may be absent on a Native-only installation.
struct InstalledComposition {
  port::Owner<LanguagePortFactory> ports{};
  std::string python, source_root;
  ChannelValidation validate{};
};
// Exactly one declaration authority supplies the resident's physical providers.
using ResidentProviders = std::variant<ExternalChannelFactory, LanguageComposition, InstalledComposition>;
[[nodiscard]] ResidentBootstrapCode run_common_resident(std::string root, std::optional<std::string> deployment, presentation::DiagnosticSink output,
                                                        channel::LocalMountMode mode, ResidentProviders providers, bool enable_tools);
}
