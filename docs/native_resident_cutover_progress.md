# Native resident cutover progress

Authoritative scope: [native_resident_cutover_plan.md](native_resident_cutover_plan.md).
The production runtime stays on legacy while the cutover is incomplete.

## 2026-12-06 — Independent resident owner target

Baseline: development commit e8c1f556 (including the separately completed
file-registry work); legacy baseline 27874658.

- Extracted the real kernel/resident.cpp reducer into a static native owner
  library, pal_native_resident_owner. Its independent build requires FF,
  Jacquard, Lease, libuv and no Python interpreter, Python headers or Portal
  Python binding. The existing extension, demo and resident drivers link
  this same target rather than compile their own copies of the reducer.
  No change to its transition topology or effect semantics.
- Removed the redundant full prompt_ir debugging copy from the normal
  request construction path (the actual semantic messages and on-demand
  prompt debug log remain). Retain the old input compatibility declarations
  until the typed request/owner boundary is cut over.
- Independent GCC Release owner build:
  build/native-resident-cutover-owner, with PAL_NATIVE_BUILD_APP=OFF,
  PAL_NATIVE_BUILD_LIVE=OFF, PAL_NATIVE_BUILD_RESIDENT_OWNER=ON.
  Actual native_resident_noexcept_test: 1/1 passed. The executable's loaded
  library dependencies contain no libpython.
- Prompt compiler/Layout regression with the existing compatible checked
  native extension: 14 passed, no skips, including absence of the debug IR.
  This is a focused frontend check, not acceptance of a new full wheel.

Not yet completed: independent resident executable/service composition,
typed two-track history/request storage, direct C++ service effects, migration
admission retirement, native checkpoint restore, control/config ownership,
the complete extension/sidecar compatibility and all release gates.

Independent owner Memcheck also passed (error exit code enabled; definite
and indirect loss checked). Rebuilt the minimal existing CPython edge against
the shared resident owner. This surfaced a pre-existing unresolved
catalog_word_alnum symbol when history payload was disabled; its definition
now follows the independently enabled catalog binding. The rebuilt edge
passed 41 focused bridge/timer/prompt tests, with four explicitly skipped
because the minimal ABI lacks registered channel bodies. Full payload/HTTP/
model checked build is separate; it is not covered by this result.
