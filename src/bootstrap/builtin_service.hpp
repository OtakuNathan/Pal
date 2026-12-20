#pragma once
#include "tool_facet.hpp"
#include "plugin_loop.hpp"
#include <uv.h>
namespace pal::native_v1::bootstrap {
// Generation-local native plugin. Only its immutable declaration participates
// in publication. Effect and delivery ownership stay with the implementation.
class BuiltinService {
  public:
    virtual void start(ToolFacetInvokeRequest, ToolReplyOwner) noexcept = 0;
    virtual bool idle() const noexcept = 0;
    virtual void settle(std::string, ToolFacetDeliveryAction, FacetReplyOwner<int> reply) noexcept {
        reply->finish(-1);
    }
    virtual void lifecycle(ToolFacetLifecycleKind, std::string) noexcept {}
    virtual ~BuiltinService() = default;
};
std::unique_ptr<BuiltinService> make_execution_service(sidecar_host::Loop loop,
                                                       std::string root) noexcept;
std::unique_ptr<BuiltinService> make_checklist_service() noexcept;
}
