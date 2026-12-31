#include <pal_native/bind_once.hpp>
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "physical_language_image.hpp"
#include "../channel/local_endpoint.hpp"
#include "../history/l3_provider_id.hpp"
#include "../detail/serial_number.hpp"
#include <map>
#include <set>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native physical registration requires explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
namespace {
// Process-scoped, cold-only allocation belongs to the stable Native host,
// not to a reloadable language image.
std::optional<std::string> allocate_ticket() noexcept {
  static detail::SerialIssuer const tickets;
  auto id = tickets.next();
  if(!id) return {};
  return "physical-" + std::to_string(*id);
}
class RegisteredFactory final {
  std::vector<PythonProviderRegistration> registrations_;
  std::optional<LanguageHostAccess> ports_;
  channel::CommandMenu menu_;
  // Provider code outlives individual endpoint connections. A replacement
  // factory starts a new namespace even at the same manifest version.
  std::map<std::string, ChannelGeneration> generations_;
  bool clean_ = true;

public:
  RegisteredFactory(std::vector<PythonProviderRegistration> value, LanguageHostAccess ports, channel::CommandMenu menu)
      : registrations_(transfer::move(value)), ports_(transfer::move(ports)), menu_(transfer::move(menu)) {}
  port::Owner<HumanPhysicalTransport> create(uv_loop_s* loop, channel::ExternalChannelDeclaration declaration, std::uint64_t prefix) noexcept {
    auto found = registrations_.begin();
    for(; found != registrations_.end(); ++found)
      if(found->provider == declaration.provider && found->version == declaration.version &&
         std::ranges::find(found->kinds, declaration.kind) != found->kinds.end())
        break;
    if(found == registrations_.end()) return {};
    auto ticket = allocate_ticket();
    if(!ticket) return {};
    if(!ports_) return {};
    auto generation = generations_.try_emplace(found->provider, ChannelGeneration{*ticket}).first->second;
    auto port = (*ports_)->create(found->module, transfer::move(ticket).value(), menu_, transfer::move(generation));
    return make_queued_human_transport(loop, transfer::move(declaration), prefix, transfer::move(port));
  }
  std::optional<ChannelGeneration> generation(std::string provider) const noexcept {
    auto it = generations_.find(provider);
    if(!ports_ || it == generations_.end()) return {};
    return it->second;
  }
  bool admit(std::vector<channel::ExternalChannelKind> kinds) noexcept {
    if(!ports_ || kinds.empty()) return false;
    auto const* first = &kinds.front();
    if(first->module != "pal.channel.native_installed_provider" || generations_.contains(first->provider)) return false;
    PythonProviderRegistration candidate{first->provider, first->version, first->module, {}};
    for(auto it = kinds.cbegin(); it != kinds.cend(); ++it) {
      if(it->provider != candidate.provider || it->version != candidate.version || it->module != candidate.module || channel::reserved_channel_kind(it->kind))
        return false;
      for(auto reg = registrations_.cbegin(); reg != registrations_.cend(); ++reg)
        if(reg->provider == candidate.provider || std::ranges::find(reg->kinds, it->kind) != reg->kinds.end()) return false;
      candidate.kinds.push_back(it->kind);
    }
    registrations_.push_back(transfer::move(candidate));
    return true;
  }
  bool refresh_menu(channel::CommandMenu menu) noexcept {
    if(!ports_) return false;
    lease::access::make_rw(menu_).assign(transfer::move(menu));
    bool ok = true;
    for(auto it = generations_.cbegin(); it != generations_.cend(); ++it) {
      auto entry = std::ranges::find(registrations_, it->first, &PythonProviderRegistration::provider);
      if(entry == registrations_.end()) {
        ok = false;
        continue;
      }
      if(entry->module == "pal.channel.native_installed_provider" && !(*ports_)->refresh_channel_menu(it->second, menu_)) ok = false;
    }
    return ok;
  }
  void release_async(uv_loop_t* loop, std::string provider, ChannelGeneration expected, Released done) noexcept {
    auto it = generations_.find(provider);
    if(!ports_ || it == generations_.end() || !it->second.matches(expected.first_ticket)) return done(ChannelRelease::stale);
    auto record = std::ranges::find(registrations_, provider, &PythonProviderRegistration::provider);
    if(record == registrations_.end()) return done(ChannelRelease::failed);
    (*ports_)->release_async(loop, record->module, transfer::move(expected),
                             Released{ff_static::bind_once(
                                 [this, it](auto finish, ChannelRelease status) {
                                   if(status == ChannelRelease::released) generations_.erase(it);
                                   finish(status);
                                 },
                                 transfer::move(done))});
  }
  ChannelRelease release(std::string provider, ChannelGeneration expected) noexcept {
    auto it = generations_.find(provider);
    if(!ports_ || it == generations_.end() || !it->second.matches(expected.first_ticket)) return ChannelRelease::stale;
    auto record = std::ranges::find(registrations_, provider, &PythonProviderRegistration::provider);
    if(record == registrations_.end()) return ChannelRelease::failed;
    auto result = (*ports_)->release_channel(record->module, transfer::move(expected));
    if(result == ChannelRelease::released) generations_.erase(it);
    return result;
  }
  bool retire(bool all_joined) noexcept {
    clean_ = clean_ && all_joined;
    if(ports_ && clean_) {
      for(auto registration = registrations_.cbegin(); registration != registrations_.cend(); ++registration) {
        auto token = generation(registration->provider);
        if(!token) continue;
        auto result = release(registration->provider, transfer::move(token).value());
        if(result != ChannelRelease::released && result != ChannelRelease::unsupported) clean_ = false;
      }
    }
    ports_.reset();
    return clean_;
  }
};
bool field(std::string_view value) noexcept { return !value.empty() && value.size() <= 4096 && value.find('\0') == value.npos; }
}
LanguageFactory make_registered_language_factory(std::vector<PythonProviderRegistration> registrations, port::Owner<LanguagePortFactory> ports,
                                                 std::vector<ReviewProviderRegistration> reviews) noexcept {
  std::set<std::string> kinds, providers;
  std::vector<channel::ExternalChannelKind> declarations;
  for(auto entry = registrations.cbegin(); entry != registrations.cend(); ++entry) {
    if(!field(entry->provider) || !field(entry->version) || !field(entry->module) || entry->kinds.empty()) return LanguageRegistryCode::invalid;
    if(!providers.insert(entry->provider).second) return LanguageRegistryCode::conflicting;
    for(auto item = entry->kinds.cbegin(); item != entry->kinds.cend(); ++item) {
      if(!field(*item) || channel::reserved_channel_kind(*item)) return LanguageRegistryCode::invalid;
      if(!kinds.insert(*item).second) return LanguageRegistryCode::conflicting;
      declarations.push_back({*item, entry->provider, entry->version, entry->module});
    }
  }
  if(!ports || (registrations.empty() && reviews.empty())) return LanguageRegistryCode::invalid;
  std::set<std::string> review_ids;
  for(auto review = reviews.cbegin(); review != reviews.cend(); ++review) {
    if(!field(review->provider) || !memory::valid_provider_id(review->provider) || !field(review->module)) return LanguageRegistryCode::invalid;
    if(!review_ids.insert(review->provider).second) return LanguageRegistryCode::conflicting;
  }
  return LanguageComposition{transfer::move(registrations), transfer::move(declarations), transfer::move(reviews), transfer::move(ports)};
}
port::Owner<ExternalChannelFactoryPort> make_registered_channel_factory(std::vector<PythonProviderRegistration> registrations, LanguageHostAccess ports,
                                                                        channel::CommandMenu menu) noexcept {
  return port::create<ExternalChannelFactoryPort, RegisteredFactory>(transfer::move(registrations), transfer::move(ports), transfer::move(menu));
}
}
