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
};
// Socket leaf paths remain inside the same private user-owned root.
inline bool local_binding(std::string_view root, std::string_view binding) noexcept {
  if(root.empty() || !binding.starts_with(root) || binding.size() <= root.size() + 1 || binding[root.size()] != '/') return false;
  auto leaf = binding.substr(root.size() + 1);
  return leaf != "." && leaf != ".." && leaf.find('/') == leaf.npos && leaf.find('\0') == leaf.npos;
}
constexpr std::size_t max_local_endpoints = 64;
using LocalSocketPlan = std::vector<LocalSocketDeclaration>;
// Detached cold declarations, before any adapter acquires authority.
struct NullSinkDeclaration {
  std::string endpoint;
};
// An explicitly supplied adapter declaration, not a discovered network target.
struct ExternalChannelKind {
  std::string kind, provider;
};
struct ExternalChannelDeclaration {
  std::string endpoint, kind, provider;
};
struct ConfiguredChannelPlan {
  LocalSocketPlan sockets;
  std::vector<NullSinkDeclaration> sinks;
  std::uint64_t unmounted = 0;
  std::vector<ExternalChannelDeclaration> external;
};
enum class LocalMountMode { recovery, configured };
enum class LocalSelectionCode { storage, missing, unsupported, ambiguous, binding };
struct LocalSelectionFailure {
  LocalSelectionCode code;
  int sqlite_code{};
};
using LocalSelection = std::variant<ConfiguredChannelPlan, LocalSelectionFailure>;
}
