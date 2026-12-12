#pragma once
#include "dialogue_effects.hpp"

namespace pal::native_v1::bootstrap {
// No resident authority comes from the plugin. A malformed body still has
// a return address so the caller can be told it was never submitted.
struct PluginTextRequest {
  TextOperation operation;
  std::string endpoint, scope, purpose, system, user;
  std::uint64_t output;
  std::optional<ir::Thinking> effort;
  std::uint32_t timeout_ms;
};
struct PluginTextRead {
  std::string ticket;
  std::optional<PluginTextRequest> request{};
};
class PluginTextPort {
public:
  virtual PluginTextRead take() noexcept = 0;
  virtual bool settle(std::string ticket, TextRunResult) noexcept = 0;
  virtual ~PluginTextPort() = default;
};
struct PluginTextGrant {
  std::string scope, purpose;
  model::replay::CatalogBinding binding;
};
using PluginTextWork = std::pair<IsolatedText, TextOperation>;
inline std::optional<PluginTextWork> bind_plugin_text(PluginTextRead read, PluginTextGrant grant) {
  if(read.ticket.empty() || !read.request) return {};
  auto input = std::move(*read.request);
  if(input.endpoint != grant.binding.endpoint || input.scope != grant.scope || input.purpose.empty() || input.purpose != grant.purpose) return {};
  return PluginTextWork{IsolatedText{std::move(read.ticket), std::move(input.scope), std::move(input.system), std::move(input.user), std::move(grant.binding),
                                     input.output, input.effort, input.timeout_ms},
                        input.operation};
}
}
