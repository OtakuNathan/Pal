#include "physical_language_image.hpp"
#include "../history/l3_provider_id.hpp"
#include <atomic>
#include <limits>
#include <set>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native physical registration requires explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
namespace {
// Process-scoped, cold-only allocation belongs to the stable Native host,
// not to a reloadable language image.
std::atomic<std::uint64_t> next_ticket{1};
std::optional<std::string> allocate_ticket() noexcept {
  auto current = next_ticket.load(std::memory_order_relaxed);
  while(current != std::numeric_limits<std::uint64_t>::max()) {
    if(next_ticket.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) return "physical-" + std::to_string(current);
  }
  return {};
}
class RegisteredFactory final : public ExternalChannelFactoryPort {
  std::vector<PythonProviderRegistration> registrations_;
  std::optional<LanguageHostAccess> ports_;

public:
  RegisteredFactory(std::vector<PythonProviderRegistration> value, LanguageHostAccess ports) : registrations_(std::move(value)), ports_(std::move(ports)) {}
  std::unique_ptr<HumanPhysicalTransport> create(uv_loop_s& loop, channel::ExternalChannelDeclaration declaration, std::uint64_t prefix) noexcept override {
    auto found = std::ranges::find_if(registrations_, [&](auto const& value) {
      return value.provider == declaration.provider && value.version == declaration.version &&
             std::ranges::find(value.kinds, declaration.kind) != value.kinds.end();
    });
    if(found == registrations_.end()) return {};
    auto ticket = allocate_ticket();
    if(!ticket) return {};
    if(!ports_) return {};
    auto port = (*ports_)->create(found->module, std::move(*ticket));
    return make_queued_human_transport(loop, std::move(declaration), prefix, std::move(port));
  }
  bool retire(bool all_joined) noexcept override {
    ports_.reset();
    return all_joined;
  }
};
bool field(std::string_view value) noexcept { return !value.empty() && value.size() <= 4096 && value.find('\0') == value.npos; }
}
LanguageFactory make_registered_language_factory(std::vector<PythonProviderRegistration> registrations, std::unique_ptr<LanguagePortFactory> ports,
                                                 std::vector<ReviewProviderRegistration> reviews) noexcept {
  std::set<std::string> kinds, providers;
  LanguageComposition result;
  for(auto& entry : registrations) {
    if(!field(entry.provider) || !field(entry.version) || !field(entry.module) || entry.kinds.empty()) return LanguageRegistryCode::invalid;
    if(!providers.insert(entry.provider).second) return LanguageRegistryCode::conflicting;
    for(auto& kind : entry.kinds) {
      if(!field(kind) || kind == "socket" || kind == "null") return LanguageRegistryCode::invalid;
      if(!kinds.insert(kind).second) return LanguageRegistryCode::conflicting;
      result.kinds.push_back({kind, entry.provider, entry.version});
    }
  }
  if(!ports || (registrations.empty() && reviews.empty())) return LanguageRegistryCode::invalid;
  std::set<std::string> review_ids;
  for(auto const& review : reviews) {
    if(!field(review.provider) || !memory::valid_provider_id(review.provider) || !field(review.module)) return LanguageRegistryCode::invalid;
    // The generic declaration currently mounts a review facet. The
    // legacy SQLite index protocol remains a separate capability.
    if(review.index_refresh && review.provider != "sqlite_vec_l3") return LanguageRegistryCode::invalid;
    if(!review_ids.insert(review.provider).second) return LanguageRegistryCode::conflicting;
  }
  result.registrations = std::move(registrations);
  result.reviews = std::move(reviews);
  result.ports = std::move(ports);
  return result;
}
std::unique_ptr<ExternalChannelFactoryPort> make_registered_channel_factory(std::vector<PythonProviderRegistration> registrations,
                                                                            LanguageHostAccess ports) noexcept {
  return std::unique_ptr<ExternalChannelFactoryPort>(new(std::nothrow) RegisteredFactory(std::move(registrations), std::move(ports)));
}
}
