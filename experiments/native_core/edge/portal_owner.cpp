#include "edge_owner.hpp"

#include <stdexcept>
#include <string>

namespace pal::native_v1::edge {

// Production session entry point. Only the opt-in application enables and links
// the declared Portal adapter; fake-owner tests need no Python runtime.
#if defined(PAL_NATIVE_PINNED_PORTAL)
std::unique_ptr<Owner> open_pinned_portal_owner(OwnerConfig config);
#endif

std::unique_ptr<Owner> open_portal_owner(OwnerConfig config) {
#if defined(PAL_NATIVE_PINNED_PORTAL)
  return open_pinned_portal_owner(std::move(config));
#else
  // No effects, no recovery write and no admission happened before this point, so
  // the original durable point stays exactly as the caller left it.
  (void)config;
  throw std::runtime_error("pinned Portal in-process binding is unavailable: python_boundary_edge needs "
                           "the Portal local source override (commit 7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0) "
                           "to build the embedded CPython session; python_edge.hpp forbids a surrogate "
                           "interpreter ABI, so PythonEdge::open reports the missing dependency instead "
                           "of opening a fallback session");
#endif
}

} // namespace pal::native_v1::edge
