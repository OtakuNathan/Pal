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

## 2026-12-06 — Separate semantic Request from owner records

Full GCC Release, Lease-checked, exception-disabled model build of the
preceding owner-target change completed; CTest **57/57** including the
existing private socket operator dogfood (build/native-resident-cutover-full,
ctest.log). This is the baseline before changing Request layout.

- Removed the generic JSON metadata member from native ir::Request.
  Shape and count projection no longer validate or branch on local
  request metadata. This does not change semantic policy, replay,
  role/part or tool validity checks. ABI 81 / IR SONAME 22 requires
  coherent rebuild and prevents loading older shape/assembly images.
- The legacy record codec explicitly owns its detached owner metadata
  (legacy_request_record.hpp); legacy record roundtrip and cache-anchor
  export retain that data. Native semantic request decoding accepts the
  old object container but never stores it in Request. The Python model
  adapter now serializes only semantic input; canonical external record
  export remains lossless.
- Removed request-metadata whitelist selection from native generation,
  auxiliary and budget admission; the retained typed budget surface
  cannot select a different codec based on an owner annotation. Actual
  request/shape policy guards remain. The separate legacy Bunshin RPC
  boundary and its existing authorization/field checks are unchanged.
- Extended the IR record/semantic differential test, each actual shape
  image offline fixture (same body bytes with/without local annotation),
  strict resident loopback generation and retained budget tests.
- Focused adapter verification against the prior compatible full native
  image: strict model tests **21 passed**, typed budget and anchor tests
  **9 passed**. The new request-layout host compiled after fixing two
  residual recovery/budget uses. The initial full rebuilt source attempt
  was deliberately stopped once unrelated concurrent file-registry work
  changed its source; coherent verification of the new ABI uses a frozen
  commit snapshot instead.

Message-level history and response satellites have not yet been separated;
the remaining message metadata checks, Python service ownership, and all
remaining cutover gates are open.
