#pragma once
#include "queued_human_transport.hpp"

namespace pal::native_v1::bootstrap {
// Host owns the physical queue transport, the image owns only the language
// port implementation and its interpreter. The C entry identifies a pinned
// C++ ABI; all owning values cross the single exact-build boundary.
class LanguagePortFactory {
public:
  virtual std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket) noexcept = 0;
  virtual bool retire(bool all_joined) noexcept = 0;
  virtual ~LanguagePortFactory() = default;
};
struct LanguageRuntimeOptions {
  std::string python_executable;
  std::vector<std::string> search_paths;
};
inline constexpr std::uint32_t physical_language_abi = 3;
struct PhysicalLanguageImage {
  std::uint32_t abi, size;
  std::unique_ptr<LanguagePortFactory> (*make)(LanguageRuntimeOptions) noexcept;
};
using PhysicalLanguageEntry = PhysicalLanguageImage const* (*)() noexcept;
inline constexpr char physical_language_symbol[] = "pal_native_physical_language_v1";

struct PythonProviderRegistration {
  std::string provider, version, module;
  std::vector<std::string> kinds;
};
enum class LanguageRegistryCode { invalid, conflicting, allocation };
using LanguageFactory = std::variant<ExternalChannelFactory, LanguageRegistryCode>;
LanguageFactory make_registered_language_factory(std::vector<PythonProviderRegistration>, std::unique_ptr<LanguagePortFactory>) noexcept;
}
