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
  std::unique_ptr<LanguagePortFactory> ports{};
  std::string python, source_root;
};
[[nodiscard]] ResidentBootstrapCode run_common_resident(std::string root, std::optional<std::string> deployment, presentation::DiagnosticSink output,
                                                        channel::LocalMountMode mode = channel::LocalMountMode::recovery, ExternalChannelFactory factory = {},
                                                        std::optional<LanguageComposition> language = {}, std::optional<InstalledComposition> installed = {},
                                                        bool enable_tools = false);
}
