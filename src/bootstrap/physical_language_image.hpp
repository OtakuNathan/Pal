#pragma once
#include "pal_native/port.hpp"
#include "queued_human_transport.hpp"
#include "review_provider.hpp"
#include "tool_facet.hpp"
#include "../history/embedding_facet.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::bootstrap {
// Host owns the physical queue transport, the image owns only the language
// port implementation and its interpreter. The C entry identifies a pinned
// C++ ABI; all owning values cross the single exact-build boundary.
struct ToolGeneration {
  std::uint64_t value;
};
// A service owner has no turn delivery or task-event authority.
struct ToolServiceProviders {
  struct Candidate {
    std::string id, version;
    bool enabled = true;
    std::vector<std::string> dependencies{};
    bool controls = false;
    bool community_observer = false;
    bool execution_extension = false;
  };
  std::vector<Candidate> candidates;
};
struct ToolFacetMount {
  std::string owned_provider;
  ToolServiceProviders services{};
};
class PluginTextPort;
class LanguagePortFactory {
public:
  virtual std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket, channel::CommandMenu = {}, ChannelGeneration = {}) noexcept = 0;
  virtual bool refresh_channel_menu(ChannelGeneration, channel::CommandMenu) noexcept = 0;
  virtual ChannelRelease release_channel(std::string module, ChannelGeneration) noexcept = 0;
  virtual bool observes() const noexcept { return true; }
  virtual std::function<bool(std::string)> observation_port(std::string) noexcept = 0;
  virtual ArchiveTokenizer archive_tokenizer() noexcept { return {}; }
  virtual port::Owner<ReviewProviderFactory> create_review(std::string module, ReviewProviderSelection, bool index_refresh) noexcept = 0;
  virtual port::Owner<ReviewSourceOperation> create_bunshin_review_source(std::string root) noexcept = 0;
  virtual ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount = {}) noexcept = 0;
  virtual port::Owner<PluginTextPort> create_text(std::string token) noexcept = 0;
  virtual bool retire(bool all_joined) noexcept = 0;
  virtual ~LanguagePortFactory() = default;
};
struct LanguageRuntimeOptions {
  std::string python_executable;
  std::vector<std::string> search_paths;
};
inline constexpr std::uint32_t physical_language_abi = 82;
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
// One stable language image owner, independent of its individual
// physical channel and storage plugin facades.
struct LanguageComposition {
  std::vector<PythonProviderRegistration> registrations;
  std::vector<channel::ExternalChannelKind> kinds;
  std::vector<ReviewProviderRegistration> reviews;
  std::unique_ptr<LanguagePortFactory> ports;
  [[nodiscard]] std::optional<ReviewProviderRegistration> review(std::string_view provider) const {
    for(auto entry = reviews.begin(); entry != reviews.end(); ++entry)
      if(entry->provider == provider) return *entry;
    return {};
  }
};
enum class LanguageRegistryCode { invalid, conflicting, allocation };
using LanguageFactory = std::variant<LanguageComposition, LanguageRegistryCode>;
LanguageFactory make_registered_language_factory(std::vector<PythonProviderRegistration>, std::unique_ptr<LanguagePortFactory>,
                                                 std::vector<ReviewProviderRegistration>) noexcept;
[[nodiscard]] inline LanguageFactory make_registered_language_factory(std::vector<PythonProviderRegistration> providers,
                                                                      std::unique_ptr<LanguagePortFactory> base) noexcept {
  return make_registered_language_factory(transfer::move(providers), transfer::move(base), {});
}

using LanguageHostAccess = lease::access::exclusive_access<LanguagePortFactory>;
std::unique_ptr<ExternalChannelFactoryPort> make_registered_channel_factory(std::vector<PythonProviderRegistration>, LanguageHostAccess,
                                                                            channel::CommandMenu) noexcept;
}
