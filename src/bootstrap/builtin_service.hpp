#pragma once
#include "tool_facet.hpp"
#include "plugin_loop.hpp"
#include <uv.h>
#include <set>
namespace pal::native_v1::bootstrap {
// Generation-local native plugin. Only its immutable declaration participates
// in publication. Effect and delivery ownership stay with the implementation.
class BuiltinService {
  using Self = BuiltinService;
  struct Operations {
    void (*start)(Self*, ToolFacetInvokeRequest, ToolReplyOwner) noexcept;
    bool (*idle)(Self const*) noexcept;
    void (*settle)(Self*, std::string, ToolFacetDeliveryAction, FacetReplyOwner<int>) noexcept;
    void (*lifecycle)(Self*, ToolFacetLifecycleKind, std::string) noexcept;
    void (*destroy)(Self*) noexcept;
  };
  Operations const* const ops_;
  template <class, class> friend class port::Instance;
  friend struct port::Release<Self>;
  explicit BuiltinService(Operations const* ops) noexcept : ops_(ops) {}
  ~BuiltinService() = default;
  template <class Box> static consteval Operations bind() {
    using Impl = typename Box::Target;
    return {.start = Box::template method<&Impl::start>(),
            .idle = Box::template method<&Impl::idle>(),
            .settle = Box::template method<&Impl::settle>(),
            .lifecycle = Box::template method<&Impl::lifecycle>(),
            .destroy = Box::destroy};
  }

public:
  BuiltinService(BuiltinService const&) = delete;
  BuiltinService& operator=(BuiltinService const&) = delete;
  void start(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept { return ops_->start(this, transfer::move(input), transfer::move(reply)); }
  bool idle() const noexcept { return ops_->idle(this); }
  void settle(std::string key, ToolFacetDeliveryAction action, FacetReplyOwner<int> reply) noexcept {
    return ops_->settle(this, transfer::move(key), transfer::move(action), transfer::move(reply));
  }
  void lifecycle(ToolFacetLifecycleKind kind, std::string turn) noexcept { return ops_->lifecycle(this, transfer::move(kind), transfer::move(turn)); }
};
// The base provider grants loan of these operations to its replacement.
std::set<std::string> execution_delegates();
enum class ExecutionSurface { basic, replacement, scoped };
FacetPolicies execution_policies(ExecutionSurface surface);
port::Owner<BuiltinService> make_execution_service(sidecar_host::Loop loop, std::string root) noexcept;
port::Owner<BuiltinService> make_checklist_service() noexcept;
}
