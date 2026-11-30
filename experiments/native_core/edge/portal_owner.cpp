#include "edge_owner.hpp"

#include <stdexcept>
#include <string>

namespace pal::native_v1::edge {

// Production session entry point for the pinned Portal in-process binding.
//
// python_edge.hpp fixes the authority: "Use the supplied pinned Portal binding, not a
// surrogate ABI. If unavailable, report the missing dependency before opening the
// session." Portal (CPython embedding/development runtime with its typed in-process
// binding, pinned at 7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0) is not part of this
// sandbox and its public C++ surface is not frozen by the accepted skeleton, so this
// module never guesses that ABI and never substitutes CPython's own C API.
//
// The pinned adapter is a separate translation unit compiled from the local Portal
// source override by the isolated build. It implements Owner by driving the fixed
// Python session schema of edge/pal_native_edge.py (see edge/README.md, "Pinned
// Portal binding"): boot(bind, open_session, restore), one typed call per effect on
// the owner thread, observe_resident(project_resident text), gate arrival through
// GatePort, seal_restart_cut, checkpoint, finish/abort evidence, shutdown.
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
    throw std::runtime_error(
        "pinned Portal in-process binding is unavailable: python_boundary_edge needs "
        "the Portal local source override (commit 7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0) "
        "to build the embedded CPython session; python_edge.hpp forbids a surrogate "
        "interpreter ABI, so PythonEdge::open reports the missing dependency instead "
        "of opening a fallback session");
#endif
}

} // namespace pal::native_v1::edge
