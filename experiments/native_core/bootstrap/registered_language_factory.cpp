#include "physical_language_image.hpp"
#include "../history/l3_provider_id.hpp"
#include <atomic>
#include <limits>
#include <map>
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
    while (current != std::numeric_limits<std::uint64_t>::max()) {
        if (next_ticket.compare_exchange_weak(current, current + 1, std::memory_order_relaxed))
            return "physical-" + std::to_string(current);
    }
    return {};
}
class RegisteredFactory final : public ExternalChannelFactoryPort {
    std::vector<PythonProviderRegistration> registrations_;
    std::optional<LanguageHostAccess> ports_;
    channel::CommandMenu menu_;
    // Provider code outlives individual endpoint connections. A replacement
    // factory starts a new namespace even at the same manifest version.
    std::map<std::string, ChannelGeneration> generations_;
    bool clean_ = true;

  public:
    RegisteredFactory(std::vector<PythonProviderRegistration> value, LanguageHostAccess ports,
                      channel::CommandMenu menu)
        : registrations_(std::move(value)), ports_(std::move(ports)), menu_(std::move(menu)) {}
    std::unique_ptr<HumanPhysicalTransport> create(uv_loop_s& loop,
                                                   channel::ExternalChannelDeclaration declaration,
                                                   std::uint64_t prefix) noexcept override {
        auto found = std::ranges::find_if(registrations_, [&](auto const& value) {
            return value.provider == declaration.provider && value.version == declaration.version &&
                   std::ranges::find(value.kinds, declaration.kind) != value.kinds.end();
        });
        if (found == registrations_.end())
            return {};
        auto ticket = allocate_ticket();
        if (!ticket)
            return {};
        if (!ports_)
            return {};
        auto generation =
            generations_.try_emplace(found->provider, ChannelGeneration{*ticket}).first->second;
        auto port =
            (*ports_)->create(found->module, std::move(*ticket), menu_, std::move(generation));
        return make_queued_human_transport(loop, std::move(declaration), prefix, std::move(port));
    }
    std::optional<ChannelGeneration> generation(std::string provider) const noexcept override {
        auto it = generations_.find(provider);
        if (!ports_ || it == generations_.end())
            return {};
        return it->second;
    }
    bool refresh_menu(channel::CommandMenu menu) noexcept override {
        if (!ports_)
            return false;
        menu_ = std::move(menu);
        bool ok = true;
        for (auto const& [provider, generation] : generations_) {
            auto entry =
                std::ranges::find(registrations_, provider, &PythonProviderRegistration::provider);
            if (entry == registrations_.end()) {
                ok = false;
                continue;
            }
            if (entry->module == "pal.channel.native_installed_provider" &&
                !(*ports_)->refresh_channel_menu(generation, menu_))
                ok = false;
        }
        return ok;
    }
    ChannelRelease release(std::string provider, ChannelGeneration expected) noexcept override {
        auto it = generations_.find(provider);
        if (!ports_ || it == generations_.end() || it->second != expected)
            return ChannelRelease::stale;
        auto record =
            std::ranges::find(registrations_, provider, &PythonProviderRegistration::provider);
        if (record == registrations_.end())
            return ChannelRelease::failed;
        auto result = (*ports_)->release_channel(record->module, std::move(expected));
        if (result == ChannelRelease::released)
            generations_.erase(it);
        return result;
    }
    bool retire(bool all_joined) noexcept override {
        clean_ = clean_ && all_joined;
        if (ports_ && clean_) {
            for (auto const& registration : registrations_) {
                auto token = generation(registration.provider);
                if (!token)
                    continue;
                auto result = release(registration.provider, std::move(*token));
                if (result != ChannelRelease::released && result != ChannelRelease::unsupported)
                    clean_ = false;
            }
        }
        ports_.reset();
        return clean_;
    }
};
bool field(std::string_view value) noexcept {
    return !value.empty() && value.size() <= 4096 && value.find('\0') == value.npos;
}
}
LanguageFactory
make_registered_language_factory(std::vector<PythonProviderRegistration> registrations,
                                 std::unique_ptr<LanguagePortFactory> ports,
                                 std::vector<ReviewProviderRegistration> reviews) noexcept {
    std::set<std::string> kinds, providers;
    LanguageComposition result;
    for (auto& entry : registrations) {
        if (!field(entry.provider) || !field(entry.version) || !field(entry.module) ||
            entry.kinds.empty())
            return LanguageRegistryCode::invalid;
        if (!providers.insert(entry.provider).second)
            return LanguageRegistryCode::conflicting;
        for (auto& kind : entry.kinds) {
            if (!field(kind) || kind == "socket" || kind == "null")
                return LanguageRegistryCode::invalid;
            if (!kinds.insert(kind).second)
                return LanguageRegistryCode::conflicting;
            result.kinds.push_back({kind, entry.provider, entry.version, entry.module});
        }
    }
    if (!ports || (registrations.empty() && reviews.empty()))
        return LanguageRegistryCode::invalid;
    std::set<std::string> review_ids;
    for (auto const& review : reviews) {
        if (!field(review.provider) || !memory::valid_provider_id(review.provider) ||
            !field(review.module))
            return LanguageRegistryCode::invalid;
        if (!review_ids.insert(review.provider).second)
            return LanguageRegistryCode::conflicting;
    }
    result.registrations = std::move(registrations);
    result.reviews = std::move(reviews);
    result.ports = std::move(ports);
    return result;
}
std::unique_ptr<ExternalChannelFactoryPort>
make_registered_channel_factory(std::vector<PythonProviderRegistration> registrations,
                                LanguageHostAccess ports, channel::CommandMenu menu) noexcept {
    return std::unique_ptr<ExternalChannelFactoryPort>(new (std::nothrow) RegisteredFactory(
        std::move(registrations), std::move(ports), std::move(menu)));
}
}
