#pragma once
#include <cstdint>
#include <string>
#include <variant>
#include <vector>
#include <string_view>

namespace pal::native_v1::channel {
// A cold socket binding, not a provider callback or transport authority.
struct LocalSocketDeclaration {
    std::string root, endpoint, binding;
    std::uint64_t unmounted{};
    bool accepts = true, detached = false;
    [[nodiscard]] bool opens() const noexcept {
        return accepts && !detached;
    }
    [[nodiscard]] bool recovery() const {
        return binding == root + "/pal.sock";
    }
};
// Socket leaf paths remain inside the same private user-owned root.
inline bool local_binding(std::string_view root, std::string_view binding) noexcept {
    if (root.empty() || !binding.starts_with(root) || binding.size() <= root.size() + 1 ||
        binding[root.size()] != '/')
        return false;
    auto leaf = binding.substr(root.size() + 1);
    return leaf != "." && leaf != ".." && leaf.find('/') == leaf.npos &&
           leaf.find('\0') == leaf.npos;
}
constexpr std::size_t max_local_endpoints = 64;
using LocalSocketPlan = std::vector<LocalSocketDeclaration>;
// Detached cold declarations, before any adapter acquires authority.
struct NullSinkDeclaration {
    std::string endpoint;
    static constexpr std::string_view provider = "null_channel";
    std::string installed_version{};
    bool enabled = true, default_enabled = true;
    bool accepts = true, detached = false;
    [[nodiscard]] bool opens() const noexcept {
        return enabled && accepts && !detached;
    }
};
// An explicitly supplied adapter declaration, not a discovered network target.
struct ExternalChannelKind {
    std::string kind, provider, version, module{};
};
struct ExternalChannelDeclaration {
    std::string endpoint, kind, provider, version;
    bool enabled = true;                   // provider preference
    bool accepts = true, detached = false; // independent endpoint preferences
    [[nodiscard]] bool opens() const noexcept {
        return enabled && accepts && !detached;
    }
};
struct ConfiguredChannelPlan {
    LocalSocketPlan sockets;
    std::vector<NullSinkDeclaration> sinks;
    std::uint64_t unmounted = 0;
    std::vector<ExternalChannelDeclaration> external{};
};
enum class LocalMountMode { recovery, configured };
// Test-only injected adapters have no manifest. Ordinary configured
// composition must obtain its provider identity from the installed roster.
enum class ExternalProviderSource { declared_manifest, injected_fixture };
enum class LocalSelectionCode {
    storage,
    missing,
    unsupported,
    ambiguous,
    binding,
    provider_manifest,
    provider_registration,
    provider_dependency
};
struct LocalSelectionFailure {
    LocalSelectionCode code;
    int sqlite_code{};
    int provider_stage = -1, provider_system = 0;
};
using LocalSelection = std::variant<ConfiguredChannelPlan, LocalSelectionFailure>;
}
