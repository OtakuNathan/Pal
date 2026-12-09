#pragma once
#include "queued_human_transport.hpp"

namespace pal::native_v1::bootstrap {
// Optional host-only language boundary. The caller initializes the
// interpreter and releases its GIL before running the common Resident.
// Explicitly supplied module registrations are independent of the
// runtime manifest parser; no executable entrypoint is read from disk.
struct PythonProviderRegistration {
  std::string provider, version, module;
  std::vector<std::string> kinds;
};
enum class LanguageRegistryCode { invalid, conflicting, allocation };
using LanguageFactory = std::variant<ExternalChannelFactory, LanguageRegistryCode>;
LanguageFactory make_python_human_queue_factory(std::vector<PythonProviderRegistration>) noexcept;
}
