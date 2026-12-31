#pragma once
#include "pal_native/port.hpp"
#include "queued_human_transport.hpp"
#include "review_provider.hpp"
#include "tool_facet.hpp"
#include "plugin_change.hpp"
#include "text_exchange.hpp"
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
    // Granted by the installed roster. The device must independently
    // declare the corresponding interface on its Portal attachment.
    bool workflow_store = false;
    bool maintenance_store = false;
    // A diagnostic slot cannot launch. Repair must re-read the declaration
    // and match the original installation directory and the host's grant.
    bool unidentified = false;
    bool installed_manifest = false;
  };
  std::vector<Candidate> candidates;
};
struct ToolFacetMount {
  std::string owned_provider;
  ToolServiceProviders services{};
  std::map<std::string, ChannelProvider> channels{};
  // Pure admission against the resident's own route declarations. No handlers cross the owner boundary.
  std::function<std::optional<std::string>(ToolFacetManifest)> validate_routes{};
};
class LanguagePortFactory {
  using Self = LanguagePortFactory;
  struct Operations {
    port::Owner<HumanQueuePort> (*create)(Self*, std::string, std::string, channel::CommandMenu, ChannelGeneration) noexcept;
    bool (*refresh_channel_menu)(Self*, ChannelGeneration, channel::CommandMenu) noexcept;
    void (*release_async)(Self*, uv_loop_t*, std::string, ChannelGeneration, Released) noexcept;
    ChannelRelease (*release_channel)(Self*, std::string, ChannelGeneration) noexcept;
    bool (*observes)(Self const*) noexcept;
    std::function<bool(std::string)> (*observation_port)(Self*, std::string) noexcept;
    ArchiveTokenizer (*archive_tokenizer)(Self*) noexcept;
    port::Owner<ReviewProviderFactory> (*create_review)(Self*, std::string, ReviewProviderSelection, bool) noexcept;
    port::Owner<ReviewSourceOperation> (*create_workflow_review_source)(Self*, std::string) noexcept;
    ToolFacetScope (*create_tool_facet)(Self*, std::string, ToolFacetMount) noexcept;
    port::Owner<PluginTextPort> (*create_text)(Self*, std::string) noexcept;
    bool (*retire)(Self*, bool) noexcept;
    void (*destroy)(Self*) noexcept;
  };
  Operations const* const ops_;
  template <class, class> friend class port::Instance;
  friend struct port::Release<Self>;
  explicit LanguagePortFactory(Operations const* ops) noexcept : ops_(ops) {}
  ~LanguagePortFactory() = default;
  template <class Box> static consteval Operations bind() {
    using Impl = typename Box::Target;
    return {.create = Box::template method<&Impl::create>(),
            .refresh_channel_menu = Box::template method<&Impl::refresh_channel_menu>(),
            .release_async =
                [](Self* self, uv_loop_t* loop, std::string id, ChannelGeneration expected, Released done) noexcept {
                  if constexpr(requires { &Impl::release_async; })
                    Box::get(self)->release_async(loop, transfer::move(id), transfer::move(expected), transfer::move(done));
                  else done(Box::get(self)->release_channel(transfer::move(id), transfer::move(expected)));
                },
            .release_channel = Box::template method<&Impl::release_channel>(),
            .observes = Box::template method<&Impl::observes>(),
            .observation_port = Box::template method<&Impl::observation_port>(),
            .archive_tokenizer = Box::template method<&Impl::archive_tokenizer>(),
            .create_review = Box::template method<&Impl::create_review>(),
            .create_workflow_review_source = Box::template method<&Impl::create_workflow_review_source>(),
            .create_tool_facet = Box::template method<&Impl::create_tool_facet>(),
            .create_text = Box::template method<&Impl::create_text>(),
            .retire = Box::template method<&Impl::retire>(),
            .destroy = Box::destroy};
  }

public:
  LanguagePortFactory(LanguagePortFactory const&) = delete;
  LanguagePortFactory& operator=(LanguagePortFactory const&) = delete;
  port::Owner<HumanQueuePort> create(std::string module, std::string ticket, channel::CommandMenu menu, ChannelGeneration generation) noexcept {
    return ops_->create(this, transfer::move(module), transfer::move(ticket), transfer::move(menu), transfer::move(generation));
  }
  bool refresh_channel_menu(ChannelGeneration generation, channel::CommandMenu menu) noexcept {
    return ops_->refresh_channel_menu(this, transfer::move(generation), transfer::move(menu));
  }
  void release_async(uv_loop_t* loop, std::string id, ChannelGeneration generation, Released done) noexcept {
    ops_->release_async(this, loop, transfer::move(id), transfer::move(generation), transfer::move(done));
  }
  ChannelRelease release_channel(std::string module, ChannelGeneration generation) noexcept {
    return ops_->release_channel(this, transfer::move(module), transfer::move(generation));
  }
  bool observes() const noexcept { return ops_->observes(this); }
  std::function<bool(std::string)> observation_port(std::string root) noexcept { return ops_->observation_port(this, transfer::move(root)); }
  ArchiveTokenizer archive_tokenizer() noexcept { return ops_->archive_tokenizer(this); }
  port::Owner<ReviewProviderFactory> create_review(std::string module, ReviewProviderSelection selection, bool index_refresh) noexcept {
    return ops_->create_review(this, transfer::move(module), transfer::move(selection), transfer::move(index_refresh));
  }
  port::Owner<ReviewSourceOperation> create_workflow_review_source(std::string root) noexcept {
    return ops_->create_workflow_review_source(this, transfer::move(root));
  }
  ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount) noexcept {
    return ops_->create_tool_facet(this, transfer::move(root), transfer::move(mount));
  }
  port::Owner<PluginTextPort> create_text(std::string token) noexcept { return ops_->create_text(this, transfer::move(token)); }
  bool retire(bool all_joined) noexcept { return ops_->retire(this, transfer::move(all_joined)); }
};
struct LanguageRuntimeOptions {
  std::string python_executable;
  std::vector<std::string> search_paths;
};
inline constexpr std::uint32_t physical_language_abi = 92;
struct PhysicalLanguageImage {
  std::uint32_t abi, size;
  port::Owner<LanguagePortFactory> (*make)(LanguageRuntimeOptions) noexcept;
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
  port::Owner<LanguagePortFactory> ports;
  [[nodiscard]] std::optional<ReviewProviderRegistration> review(std::string_view provider) const {
    for(auto entry = reviews.begin(); entry != reviews.end(); ++entry)
      if(entry->provider == provider) return *entry;
    return {};
  }
};
enum class LanguageRegistryCode { invalid, conflicting, allocation };
using LanguageFactory = std::variant<LanguageComposition, LanguageRegistryCode>;
LanguageFactory make_registered_language_factory(std::vector<PythonProviderRegistration>, port::Owner<LanguagePortFactory>,
                                                 std::vector<ReviewProviderRegistration>) noexcept;
[[nodiscard]] inline LanguageFactory make_registered_language_factory(std::vector<PythonProviderRegistration> providers,
                                                                      port::Owner<LanguagePortFactory> base) noexcept {
  return make_registered_language_factory(transfer::move(providers), transfer::move(base), {});
}

using LanguageHostAccess = lease::access::exclusive_access<LanguagePortFactory>;
port::Owner<ExternalChannelFactoryPort> make_registered_channel_factory(std::vector<PythonProviderRegistration>, LanguageHostAccess,
                                                                        channel::CommandMenu) noexcept;
}
