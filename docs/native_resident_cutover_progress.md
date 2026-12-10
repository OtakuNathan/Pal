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

### Coherent snapshot verification

Source: c1e7ec3956454330acdd66088123c0c2654b67fa, frozen detached
checkout build/native-cutover-source-5e306dc6 (advanced from the original
5e306dc6 request-layout commit only for the subsequent test-driver fixes).
Independent legacy source: 278746586f47da59a16db6e36b60e8378a3792bf,
clean detached checkout build/native-cutover-legacy-27874658. Build:
build/native-cutover-request-5e306dc6, GCC Release, Lease checking,
exception-disabled model ABI. Loaded dependencies resolve IR SONAME 22
and model host SONAME 81 from this build. Neither source nor binaries use
the concurrent execution work in the live development worktree.

- Full CTest: **57/57**, including existing private resident/control
  socket dogfood and all four actual shape image fixtures. Each image
  now generates the same bytes with and without arbitrary owner data.
- Focused strict model, anchor, and typed budget tests from this same
  new ABI: **30 passed**.
- IR, independent legacy wire, SDK/independent protocol corpora,
  model service, auxiliary, ABI and L/R projection pytest:
  **476 passed, 9 skipped**. Eight skips were non-Responses compact
  cases; the incompatible image test was separately rerun with
  the previous ABI 80 image root, and the ABI suite passed 2/2.
  This directly demonstrates previous-layout rejection before mounting.
- New independent process oracle: **4/4** (one per shape).
  legacy_wire_oracle.py invokes the pinned legacy codec in an isolated
  Python interpreter, verifies every imported pal module belongs to
  that checkout, and receives only canonical fixture input. The actual
  native projection driver submits to a local fixture provider. Full,
  sealed and reused L/R inputs have byte-identical native wire with
  different request owner annotations; decoded wire matches the
  independent legacy output. This is a wire-level oracle, not yet a
  full independent legacy resident process comparison.
- Valgrind Memcheck: all four actual shape images passed (error exit
  for invalid accesses and definite/indirect loss, real DSO lifecycle).
  No claim of whole-process leak freedom.
- No state topology was changed; these tests are not a new TLC proof.

No production activation, provider credentials or real provider
submissions. The next structural cutover is message-level model
controls/owner records and their history projection, followed by the
native service/turn ownership switch.

## 2026-12-06 — Message diagnostic owner and independent CLI comparison

Implementation 36a5edc7; test harness/regression update 5a9c9ae5.
Provider-reported response diagnostics now reside in an independent
MessageOwnerRecord field in native storage, not in the general message
metadata map. The actual decoder writes the owner record directly.
The old record decoder/importer and explicit durable export retain
provider diagnostics. The semantic request and budget encoder does not
serialize or validate those diagnostics; local record validation is
performed at owner import/seal. The Python compatibility DTO has a
separate diagnostic field, so the legacy request route cannot reject
a later turn merely because a previous response contained diagnostics.
Other message owner metadata and model control fields remain migration
debt; this is not the completed Message IR separation.

The native layout is now ABI 82 / IR SONAME 23. Frozen build
build/native-cutover-message-diagnostics was compiled from 36a5edc7;
its detached source checkout build/native-cutover-source-36a5edc7 was
advanced to 5a9c9ae5 for test-only changes. The modified native/Python
business sources are identical between these two commits.

Evidence:
- GCC Release / Lease checking / exception-disabled model ABI full
  CTest **57/57**. The extension resolves the new IR and host SONAMEs.
- IR/History/Strict Model/SDK and independent protocol tests
  **467 passed, no skips**. New tests check old record roundtrip,
  rejection of malformed diagnostic records at import, actual native
  history readback, a stable L pin after diagnostic-only update, and
  a real following model generation with no diagnostic leakage.
- Real HTTP/direct projection, budget and anchor checks plus new
  independent CLI test **16 passed, no skips**.
- Independent legacy process test uses the exact clean 27874658 checkout
  and a separate isolated candidate process through their actual
  pal run / pal client commands. Both use only a private temporary
  runtime, synthetic key and local HTTP fixture; the child environment
  does not inherit provider credentials. Both perform two normal
  messages with a human think update, graceful shutdown, restart
  without reprovisioning, and a third message with restored history.
  The same model/effort result and three generation submissions are
  verified. Actual legacy codec wire comparison remains separately
  covered for all four shapes. Cross-shape interactive full independent
  resident comparison is still outstanding.
- Mypy contracts: 103 source files, no issues. Valgrind Memcheck of
  four actual shape images and the standalone Resident driver: all
  passed. No new state topology or TLC proof is claimed.

This preserves and improves the actual legacy oracle baseline but
does not yet remove the Python TurnExecutor/LLMRuntime ownership.
The next cutover is the remaining typed per-message model controls
and local history owner data, rather than adding more whitelist entries.

## 2026-12-06 — Typed chronological strategy controls

Implementation e9c60003 and 0fcbe342. Native message model controls now
represent chronological effort changes and cache continuity boundaries
as typed values. The old metadata representation is consumed at the
record converter/seal boundary; noncanonical legacy spelling is retained
only for durable roundtrip. The native history owner authors the typed
events directly. Shape encoding, replay review, budget fingerprints,
history projection and projection equality consume these controls.

An intermediate regression exposed two old route-only effort markers
which lacked a level. They still establish historical route evidence,
but cannot authorize an effort update. The final implementation keeps
this distinction explicitly as a malformed event with optional binding.
This fixes both regressions without relaxing shape validation. Cache
continuity preserves old zero/false marker semantics; nonzero legacy
markers remain local records, not model boundary events.

ABI 84 / IR SONAME 25. Exact detached source 0fcbe342 at
build/native-cutover-source-0fcbe342, Release artifact
build/native-cutover-control (also includes independent file registry
commit 707817c4). Evidence:
- Full CTest 57/57, including actual native host and operator dogfood.
- Focused IR, history/turn, strict model, budget, auxiliary, economic
  wire and L/R regressions: 360 passed, 8 expected skips because the
  auxiliary Compact operation is Responses-only.
- Independent legacy wire oracle and SDK protocol corpus: 224 passed.
- No state topology changes; no new TLC proof claimed.

The remaining message owner metadata, protocol receipt ledger and
production Python business-owner dependencies are not resolved by this
change. This is not a production cutover. No activation performed.
- The independent CLI normal-turn/think/restart case passed again.
  The separate independent socket matrix now also passes on both
  exact legacy and ABI 84 native candidate processes: Responses ->
  Anthropic -> Completion -> Interactions, a normal generation after
  each switch, with actual local provider submissions asserted.
  The oracle records the legacy panel correlation defect rather than
  requiring the native candidate to reproduce it. Intermediate
  Compact progress receipts are not mistaken for a completed switch.
  This exercises the existing hybrid candidate, not the future
  independent Native Service composition.
- Additional verification on the exact ABI 84 artifact (not later
  execution changes): Memcheck passed all four offline shape-image
  drivers with error-exitcode enabled and definite/indirect leaks
  treated as errors. This checks the actual DSO load/use/unload path,
  not the entire production process.
- Test-only commits 0c83579f and fd5514ea additionally verify final
  endpoint restoration after restart, ordinary Unicode user text,
  and repeated portable/native journal reopen with owner records.

## 2026-12-06 — Conversation provenance owned by native history

Implementation 72260c93 and 16646e1d (model ABI 85 / IR SONAME 26).
Origin and timestamp are native MessageOwnerRecord values, separated from
the generic map at legacy import and seal. Native history writes them
directly. Non-string legacy values and absent/null distinctions survive
durable export. Merged interjections restore annotations in each source's
nested durable provenance. Model equality and semantic encoding exclude
these annotations; unknown model metadata remains subject to admission.
Existing durable and model projections retain their corresponding views.

Artifact build/native-cutover-conversation was compiled from detached
72260c93 and incrementally rebuilt at 16646e1d. Detached source advanced
to 007c9bfa for test/documentation changes only. The complete candidate
extension and four shape images were rebuilt against ABI 85. Evidence:
- Exception-disabled canonical IR: 42 passed.
- Targeted CTest: history, history shape repair and four DSO images, 6/6.
- Independent wire oracle with owner annotation variants and public SDK
  protocol corpus, 224 passed.
- Live-extension history, strict model, switch, mapped journal,
  independent legacy resident and L/R projection regression: 293 passed,
  no skips. This includes recovery of the merged-interjection regression
  found on the initial run. The detached wire test now independently
  checks typed conversation fields and remaining generic metadata gates.
- Memcheck of the four actual shape images and rebuilt standalone turn
  table passed for invalid access and definite/indirect losses.

No state topology was changed and no new TLC proof is claimed. The full
independent Native Resident service graph remains outstanding, as do the
remaining generic message owner fields and protocol receipts. The
Python DTO still reads the same durable legacy fields. No production
activation or full CTest result is claimed for this ABI.

## 2026-12-06 — Typed merged interjection provenance

Implementation 6565b989, model ABI 86 / IR SONAME 27. Native history
authors a typed source inventory directly, preserving source IDs, nested
metadata and optional conversation text. The legacy converter imports
canonical provenance into this record and retains malformed/noncanonical
old values in the owner record. Durable export preserves both cases;
semantic message encoding and model equality omit the source inventory.

Exact detached source build/native-cutover-source-6565b989 and Release
artifact build/native-cutover-interjection. Evidence:
- Targeted CTest (turn table, shape repair, four actual images): 6/6.
- Exception-disabled canonical IR, independent legacy wire, and SDK
  protocol corpus: 271 passed.
- Live-extension history, strict model, switch, mapped journal,
  independent legacy resident and L/R projection: 293 passed.
- Actual channel-to-followup-and-checkpoint interjection cases: 4 passed.
- Memcheck of four shape images and standalone turn table passed.
No state topology changes; no new TLC claim. Full independent Native
Resident composition and remaining owner metadata are outstanding.

## 2026-12-06 — Continuity identity and historical channel data

Implementation f101cfff, model ABI 87 / IR SONAME 28. The native
Compact history producer authors the typed continuity identity; old
sender/source/control satellites are opaque owner-only values. The same
durable export handles merged interjection sources. Channel ingress
normalization/control interpretation is unchanged. Legacy values roundtrip
and model encoding/projection equality omit all migrated owner annotations.
The remaining snapshot reference and policy metadata gates are unchanged.

Exact detached source build/native-cutover-source-f101cfff and Release
artifact build/native-cutover-channel-record. Evidence:
- Targeted CTest (turn table, shape repair, four actual shape images): 6/6.
- Exception-disabled IR, independent legacy wire, SDK corpus: 274 passed.
- Live-extension history, strict model, switch, mapped journal,
  independent legacy resident and L/R projection: 293 passed.
- Compact/continuation focused regression: 58 passed.
- Channel ingress: 8 passed; actual channel interjection to followup
  and checkpoint: 4 passed.
- Memcheck of four shape images and standalone turn table passed.
No state topology changes. Full native service graph and additional
message owner data remain outstanding; no full CTest or activation claim.

## 2026-12-06 — Native restored-prefix reconciliation

Implementation b8da11f6, 8f6ffc76, dcc5ce51, test e845645c.
Checkpoint restore now prepares the normalized turn inventory in one
detached publication. The native HistoryTable owns saved-prefix
comparison and retained intra-cut count through its Portal contract.
Install checks the final cut using scalar table extent facts. Neither
operation materializes the restored frozen prefix through Python.
The strict native profile requires HISTORY_RESTORE_CUT_ENABLED.

The cold legacy payload decoder/normalizer remains in Python, including
draft recovery and persisted generation identity construction. This
change preserves that existing normalization and its authorization
boundaries; it retires the subsequent redundant resolved-record reads.

ABI 87 artifact build/native-cutover-channel-record incrementally
rebuilt at dcc5ce51; source checkout advanced to e845645c (test only).
- Native restore tests prohibit Python record readback during preparation
  and install, including unchanged/repaired complete and intra-turn cuts:
  5 passed.
- Portable recovery/checkpoint/profile regressions: 43 passed.
- Targeted CTest (turn table, shape repair, four model images): 6/6.
- Live history, strict model, switch, mapped journal, independent legacy
  resident and L/R projection regression: 297 passed.
- Mypy contracts: 106 source files, no issues.
- Synthetic 1000-turn / 2000-message settled-history restore preparation,
  same ABI 87 extension, five samples each: median 114.8 ms using Python
  sources at 6565b989, 98.7 ms at e845645c (~14% lower latency). Measured
  from prepare_restore_state entry to result, excluding disk I/O.
No state topology changes or production activation.

## 2026-12-06 — Native prepared restore owner stamp

Implementation 600001df/da20fa5b, standalone driver c125aa94.
The table owner now prepares a complete detached OwnerStamp over the
normalized native history. It owns the intra-cut comparison, generation
and revision changes, recovery UUID and exhaustion checks. The former
scalar comparison Portal entry was replaced by the typed OwnerStamp
contract; strict native composition requires HISTORY_RESTORE_STAMP_ENABLED.
No root is installed on preparation failure. The cut authority itself
reuses the same value schema and existing Jacquard lifecycle.
The raw legacy payload normalizer remains a separate outstanding stage.

ABI 87 artifact build/native-cutover-channel-record rebuilt at 600001df;
detached source advanced to c125aa94 (type-only imports and driver test).
Evidence:
- Live native history, strict model, model switch, mapped journal,
  independent legacy resident and L/R projection: 299 passed.
- Seven restore tests, including UUID creation without Python uuid4,
  complete/intra-turn cuts and overflow refusal before install.
- Portable recovery/checkpoint/profile: 43 passed; Mypy 106 files clean.
- CTest turn table, history cut, shape repair and four shape images
  passed (7 distinct tests). Standalone stamp test and Memcheck passed.
- The architecture import-cycle check fails on the pre-existing
  pal.execution.file_state -> pal.execution.file_reference_locks ->
  pal.execution.file_state cycle. Reproduced against frozen 6565b989;
  not attributed to this restore change. No full CI success claimed.
No state topology was changed. No new TLC verification claimed.

## 2026-12-06 — Native cold history-root import

Implementation ace1c51c, driver 60156dec. One native Portal operation now
validates the persisted root record, compares its saved frozen history
and prepares the full OwnerStamp. The compatibility edge preserves
legacy Python string coercion only; native validates required fields,
integer counters, abandoned-run diagnostics and cut extents before
install. Strict composition requires HISTORY_RESTORE_ROOT_ENABLED.
L1 raw message normalization remains outstanding.

ABI 87 artifact build/native-cutover-channel-record rebuilt at ace1c51c
(includes independent file-read commit 0701944a); detached source advanced
to 60156dec for the standalone test only.
- Native history/switch/journal/strict model/L-R/independent resident:
  306 passed.
- Cold restore focused cases: 14 passed, including corrupt root and
  legacy identity coercion parity.
- Portable checkpoint/recovery/profile: 43 passed.
- Targeted CTest 7/7; exception-disabled raw root import driver and
  Memcheck passed. Mypy 107 files clean.
- Commit 9fe00a8a removed the previously demonstrated file_state /
  file_reference_locks import cycle by moving only the shared constant
  to the existing value contract. File state cache tests passed.
  Architecture checking then exposed the separate existing cycle
  native_logical_state -> native_file_operations -> native_file_commit
  -> native_logical_state. The entire architecture gate is still red.
No change to state topology or production activation.

## 2026-12-06 — Native model effort setting decision

Implementation c47df510. The native model policy owns declared versus
model-image-supported effort validation, persisted/default selection and
whether the persistent setting needs correction. Strict model composition
requires the Portal operation; the Python repository remains the external
database effect and the compatibility edge normalizes legacy strings.
This does not complete the persistent endpoint/settings owner.

ABI 87 extension/host rebuilt from c47df510 in
build/native-cutover-channel-record. Strict model, model switch,
Responses route, independent legacy resident and auxiliary model
regressions: 153 passed, eight expected shape-specific Compact skips.
Mypy: 107 files clean. No state topology changes.

## 2026-12-06 — Native model switch assessment

Implementation 8158a7a2. The model owner now performs guarded history
measurement, fixed-surface measurement and the switch/Compact advice
decision in one typed model-host Portal operation on the existing FF lane.
Only the three replay-binding incompatibilities become Compact advice;
other failures preserve the failing measurement stage. Its two cache
scopes are internal to the owner, separate from generation boundaries.
Strict composition requires MODEL_SWITCH_ASSESSMENT_ENABLED. The initial
request preparation and endpoint/settings transaction still run in Python;
the LLMRuntime owner has not been removed.

ABI 87 extension/host rebuilt from 8158a7a2, with exact detached source.
- Model switch, strict native model, Responses route, independent legacy
  resident, shape auxiliary and budget regression: 180 passed, eight
  shape-specific Compact skips and two budget driver build skips.
- The warm-switch test verifies one model-host assessment per switch,
  no frozen history preparation in that assessment, and no provider I/O.
- Mypy 107 files and exception-disabled human-control owner CTest passed.
No state topology changes or production activation.
- Subsequently built the exception-disabled native budget driver from
  8158a7a2 and reran the budget suite: 29 passed, no skips. The two
  build-related skips above are resolved (182 distinct tests passed).

## 2026-12-06 — Journal snapshot validation authority

Implementation ae9c4887/09fb83ef. The existing FF journal owner is now
the sole snapshot schema/value validator on its selected native disk
path: the facade submits MessagePack values on full, delta and reset
operations without an additional Python snapshot-schema decision. On
read the detached decoder only converts the owner's already bounded,
encoded value and binds sequence/spec to the returned receipt. The
portable decoder retains its independent recursive validation. Native
identity checks preserve the former Python blank-string rule including
Unicode whitespace. The new binding refuses an older extension without
the snapshot authority contract. This does not remove the Python
RuntimeSnapshotCoordinator, module payload preparation, or memory-shell
owner.

Exact ABI 87 extension rebuilt from 09fb83ef in
build/native-cutover-channel-record (includes independent file-text
commit e4f1064e). Evidence:
- Real native/portable disk parity, compact and resident checkpoint,
  runtime state, profile and independent legacy resident: 66 passed,
  no skips. Invalid full save/reset envelopes leave the committed head
  unchanged in both native blocking and async cases.
- Mypy: 108 files clean. Exception-disabled native resident journal
  CTest passed; Valgrind: zero errors, zero definite/indirect loss,
  200 bytes still reachable.
- Synthetic 1000-turn / 2000-message, 1,115,878-byte decoded checkpoint,
  21 interleaved samples: Python receipt value conversion median
  9.99 ms with independent recursive validation vs 3.70 ms without
  (~63% less conversion latency). This excludes native replay, crypto,
  I/O and subsequent restore; not an end-to-end speedup claim.
No state topology change, new TLC proof or production activation.

## 2026-12-06 — Resident identity projection owner

Implementation ddc62f9a, frozen-epoch integration test 76c0a5bc.
Native composition now requires the identity projection binding. The
detached persona/preferences snapshot and prepared prompt text are
published together by a C++ owner; a failed publication leaves the
preceding projection intact. Python IdentityService is the repository
adapter and compatibility DTO reader, no second projection on the
native path. The ordinary prompt reads cached native text rather than
copying persona/preference profiles or sorting/rendering preference
entries. Arbitrary preference JSON/display conversion remains at the
cold database edge. A pinned system view is passed by value, and the
L1 owner still commits persona changes only at a successful Compact
epoch. SQLite persistence and the enclosing Python PromptCompiler
remain separate outstanding owner migrations.

Exact ABI 87 extension rebuilt at ddc62f9a, detached source advanced
to 76c0a5bc for the integration test.
- Native identity, frozen preamble, runtime prompt facts, object
  inspection, native profile and independent legacy resident: 37
  passed. Subsequently reran native identity plus frozen preamble with
  the real IdentityProjection in the native L1 compact/restore case:
  12 passed (subset, not additive).
- Exception-disabled identity driver passed; Memcheck reports no lost
  or reachable blocks and zero errors. Mypy 109 files clean.
- Synthetic 100 user preference entries, 9 interleaved runs of 1000
  direct identity fragment builds: 49.99 ms portable vs 3.80 ms native
  (about 13x throughput for this component; not whole-turn speedup).
No state topology change or production activation.

## 2026-12-06 — Native model settings persistent owner

Implementation 605b9c1b/9080db73; standalone batch proof b7fb97f2.
The strict resident now binds an actual SQLite settings owner on the
existing FF model lane. Reads and writes use the existing
pal_runtime_settings table; no new database or data migration. The
selection CAS compares the stored active ID under the database write
transaction and commits active endpoint plus effort together. Both
values roll back on a failed second write. Status/SQLite code/cleanup
and write extent cross Portal. The prior Python transaction is still
used only by independent portable/test repository compositions.
The durable native path does not call split Python setter methods.
The legacy llm:settings plugin contract remains intact: its compatible
context manager hands detached read expectations and writes to one
atomic native batch, with nested discard/read-your-writes at the edge,
rather than holding a second SQLite owner.
The C++ ledger authorization/receipt still has Python control-effect
wiring and ordinary endpoint selection/LLMRuntime remains outstanding.
SQLite I/O is synchronous on the model FF lane, not yet an independent
asynchronous DB effect. No access or provider behavior was changed.

Build requires SQLite3 >= 3.24 (standard CMake dependency). This local
machine lacks system development headers, so the matching Debian
3.46.1-7+deb13u2 dev package was extracted under build/dependencies,
SHA256 checked against installed package metadata, and linked to the
existing system libsqlite3.so.0. No system package or live DB was changed.
Exact ABI 87 extension rebuilt from 9080db73; detached source advanced
to b7fb97f2 for the driver. Evidence:
- Native model settings, switch, strict model, Responses route,
  independent legacy resident and auxiliary: 157 passed, eight expected
  shape-specific Compact skips.
- Actual SQLite fixtures exercise missing database refusal without
  creation, stale external selection, Unicode whitespace, second-write
  rollback, reopen, real cold LLMRuntime selection, plugin settings
  contract, nested discard and conflicting batch. Model selection does
  not mount generation or call provider I/O in the fixture.
- Mypy 110 files clean; exception-disabled model settings and human
  control owner CTests passed; settings driver Memcheck zero errors and
  zero live blocks.
No new state topology or production activation.

## 2026-12-06 — Native durable identity owner

Implementation fd186e56, independent default bootstrap parity 8bdcc7b5.
The resident now uses the native durable IdentityRepository instead of
constructing a Python/Peewee identity repository. Existing persona and
preference tables are read under one coherent SQLite transaction. The
default/bootstrap changes and timezone update have typed native
transactions and preserve arbitrary stored preference JSON, original
creation timestamps and non-default configuration. Identity storage
has a dedicated FF lane with a leased OwnerCell; the synchronous Portal
edge releases the interpreter while joining the typed receipt, and
shutdown releases the repository binding. The previously migrated
ProjectionOwner remains the sole published profile/prompt owner.
The arbitrary user JSON/legacy Python display converter remains a cold
compatibility boundary; no Python ORM or repeated preference rendering
is on the native identity path. Setup/wizard and independent portable
runtime retain their legacy repository. Shared SQLite RAII and whitespace
helpers are reused by the model settings store, with its existing
behavior and tests preserved.

ABI 87 extension rebuilt from fd186e56; detached source advanced to
8bdcc7b5 for the additional test. Live Portal now requires SQLite >=3.24;
same verified local development package as the model settings build.
- 68 tests passed across native identity, projection, frozen preamble,
  runtime prompt facts, object inspection, native model settings,
  strict model and independent legacy resident. Additional independent
  initial defaults/unchanged timestamp test passed (69 distinct tests).
- Real legacy-schema fixtures exercise opaque large integers and Unicode,
  no Python ORM access in selected native identity operations, missing
  DB refusal, second-table rollback, close and reopen.
- Mypy 111 files clean; exception-disabled identity repository/projection
  and model settings CTests passed. Identity storage driver Memcheck
  reports zero errors, zero definite/indirect/possible loss, 200 bytes
  still reachable (as in the journal FF lane baseline).
No state topology change or production activation.

## 2026-12-06 — Native typed startup configuration

Implementation f24784a7. The native bootstrap no longer calls the
portable TOML loader for its resident configuration. A single native
typed field schema declares the 33 configuration fields and defaults,
drives the exception-disabled parser, and generates the Portal
converter. The C++ loader is also available through the independent
pal_native_config library; its standalone driver has no libpython
dependency. Missing/corrupt file behavior preserves legacy defaults
with distinguishable typed receipts and warnings rather than silent
parse success. Valid scalar coercion and URL/schedule normalization
are compared against the independent Python loader. Nonfinite,
unrepresentable and non-scalar text inputs are explicit native
refusals/normalizations, not unsupported values silently accepted.
Python still receives the existing RuntimeConfig value DTO while the
enclosing resident service owners are being migrated; this is not
completion of the entire configuration/module owner.

Build uses toml++ 3.x headers, header-only. Matching local Debian
3.4.0+ds-0.2+b1 development package was SHA256 verified and extracted
under build/dependencies; no system install. CMake and wheel accept
PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR. Actual build flags verified
-fno-exceptions, TOML_EXCEPTIONS=0 and TOML_HEADER_ONLY=1.

ABI 87 extension rebuilt and tested from exact f24784a7:
- Native/portable configuration, wizard, native identity, strict
  model and independent legacy resident: 107 passed, no skips.
- All 33 native values tested against portable defaults and overrides;
  legacy aliases, valid scalar/temporal conversions, malformed file,
  negative/duplicate schedule and URL normalization and diagnostics.
- Mypy 112 source files clean. Exception-disabled native configuration
  driver CTest and Memcheck passed; zero live blocks and zero errors.
No state topology change or production activation.

## 2026-12-06 — Native model endpoint catalogue

Implementation 89e861f2; explicit LLMMetadata conversion ed0d2183 and
field-order parity 78a5d459. Strict native bootstrap no longer constructs
Peewee endpoint or runtime-settings repositories. Catalogue reads run
on the existing native model SQLite/FF owner lane, ordered and filtered
as the legacy database contract. The typed .def generates the 22-column
storage row, SQL projection, decoder and Portal converter. Each enabled
row is validated at the existing cold endpoint DTO boundary; arbitrary
JSON extension values preserve integer precision and metadata. The
resolver retains immutable, validated LLMEndpointSpec values and
publishes a refresh only after its full candidate is valid. This removes
the resident ORM object inventory but does not yet retire the Python
endpoint-spec validation or LLMRuntime/controller owner.

The first independent real-resident run exposed a legacy
dataclasses.asdict/deepcopy failure on nested immutable JSON mappings.
Replaced that reflection in LLMMetadata.to_payload with an explicit
typed DTO conversion, retaining legacy field order/optional omission.
No mutable endpoint or compatibility fallback was reintroduced.

Exact ABI 87 extension rebuilt from 89e861f2, detached source advanced
to ed0d2183 and then 78a5d459 for the Python-only fixes.
- Endpoint catalogue, settings, switch, strict native model, Responses
  route and independent legacy resident: 116 passed, no skips after
  fixing the real CLI turn and cross-shape failures.
- Final field-order commit retested catalogue/metadata, prompt facts,
  and independent legacy resident: 15 passed (subset plus prompt tests).
- Actual legacy-schema fixture covers enabled/disabled ordering, optional
  columns, Unicode, large JSON integers, immutable external-edit refresh
  and no partial publication on invalid SQLite or JSON rows. Strict
  private composition asserts the native repository and sealed specs.
- Mypy 113 files clean, exception-disabled settings/catalogue driver
  CTest and Memcheck passed (zero live blocks, zero errors).
- 7 interleaved runs of 10,000 endpoint DTO admissions, median 126.54 ms
  from ORM rows vs 1.00 ms from sealed specs. This measures avoidance
  of repeated validation/conversion only, not provider or turn latency.
No state topology or production activation change.

## 2026-12-06 — Native resident usage ledger

Implementation 6ab5c321. Strict native composition binds the native
usage statistics ledger on the existing model FF owner lane; it no
longer creates a Python LLMUsageLedger/RLock aggregate. Typed detached
receipt facts preserve logical request versus physical attempt counts,
exact identity deduplication, provider-reported field intersection,
latest request footprint, unknown cost/cache partition counts and
separate keepalive accounting. The 39-field report schema generates
the native report and Portal conversion; status readers receive the
same dictionary surface. C++ precomputes endpoint/total candidates
and checks numeric overflow before publishing either. Invalid or
unavailable accounting is a typed refusal, not a portable fallback.
Existing Python effect receipts still invoke the typed adapter;
provider submission, access, retry and execution behavior were not
changed. This migrates passive resident statistics, not the remaining
Bunshin or high-level generation controller.

ABI 87 extension rebuilt at exact 6ab5c321 (includes independent
file-cancellation commit 02adb8f0):
- Native ledger, portable usage, keepalive, strict model, Responses
  route and independent legacy resident: 106 passed, no skips.
- Independent legacy ledger parity across 240 deterministic mixed
  events with a full snapshot comparison after every event, including
  duplicates, unknown report fields, keepalive, negative counters,
  multiple endpoints and failure receipts. Four concurrent producer
  threads verify one native owner deduplicates exact attempts.
  Overflow/invalid-fact refusal preserves both published aggregates.
- Mypy 114 files clean. Exception-disabled usage driver CTest and
  Memcheck passed, zero live blocks and zero errors.
- Seven interleaved runs of 2,000 synthetic attempt receipts plus one
  snapshot, excluding host construction/shutdown: median 24.67 ms
  portable, 17.91 ms native (~27% less component latency). This is not
  provider or whole-turn performance.
No state topology or production activation change.

## 2026-12-06 — Native resident checkpoint manifest

Implementation dabbb865. The native resident now calls one typed
manifest contract for the runtime-spec fingerprint, deterministic
module ordering, exact module/schema admission and the legacy schema
fingerprint proof. The C++ value-only library is linked into the
resident owner target and exported through Portal; it carries only
module descriptors and stored-record shape facts, not payloads,
callbacks or executable state. It reproduces legacy canonical UTF-8
JSON and SHA-256 bytes. The existing historic empty-checklist addition
is the only admitted module-set upgrade; unreadable versions, extra
modules, duplicate descriptors and an unproven legacy digest are
explicit refusals. Complete manifest validation precedes preparation
of any module payload. Existing payload codecs, snapshot header
validation, callback preparation/install and checkpoint coordination
remain separate migration debt; no execution or recovery behavior
was added.

Exact ABI 87 native image rebuilt at dabbb865:
- Native manifest, runtime state, legacy resident checkpoint, native
  compact checkpoint, mapped journal, native profile and independent
  legacy resident CLI: 69 passed, no skips. The independent real CLI
  comparison includes process restart and cross-shape model switches.
- Standalone driver covers fixed independent SHA-256 vectors, ordering,
  duplicate IDs, exact admission, old-schema proof and refusals.
  Python oracle adds Unicode/escaping and empty-registry parity plus
  synthetic payload preparation ordering and refusal before callbacks.
- Exception-disabled driver CTest and Valgrind Memcheck passed:
  zero live blocks, zero memory errors. Mypy 115 source files clean.
- Separate import-boundary run exposed the pre-existing
  `pal.execution.file_edit -> pal.execution.native_file_text ->
  pal.execution.file_edit` cycle (both imports verified in dabbb865's
  parent); 18 other portable tests in that run passed. This is not a
  clean architecture gate and was not modified by this checkpoint
  change.

No state topology changes, production deployment or remote CI.

## 2026-12-06 — Resident delivered dialogue stream accumulator

Implementation 6c3c3555, Portal constructor correction 9c32972d.
The native resident binds a single C++ reply-stream owner at composition;
the old Python per-turn fragment dictionary is no longer instantiated.
This owner only accumulates already delivered visible dialogue, not
provider reasoning, model invocation or execution activity. Detached
typed append/take facts retain insertion order, first-fragment clock,
explicit final text precedence, partial reply consumption and empty
fragment behavior. The instance is used synchronously on the resident
callback lane, no borrowing across threads, no extra scheduling or lock.
Python supplies the same clock and passes the detached reply to existing
history publication; archive redaction, storage and lifecycle policies
are unchanged. No new state machine topology was introduced.

Exact ABI 87 extension rebuilt at 9c32972d after Portal rejected the
zero-argument proxy constructor; the explicit one-stream reserve hint
uses the supported typed constructor.
- Native accumulator, resident history/archive, resident checkpoint,
  manifest, mapped journal and independent legacy CLI: 67 passed,
  no skips. Portable-only archive/checkpoint subset: 36 passed.
- Randomized 2,000-event native/portable comparison includes empty
  fragments, interleaved turns, final overrides, embedded NUL, Unicode,
  clear and pending order. A 10,000-fragment exact body and two
  independent instances are also verified; partial archive receipt
  retains legacy provenance.
- Mypy 116 source files clean. Exception-disabled standalone driver
  CTest and Memcheck passed: 18 allocations/frees over a 100,000-delta
  stress case plus other checks, zero live blocks and zero errors.
- 11 interleaved local trials, one synthetic Unicode stream, including
  Portal append and terminal take but excluding construction, clock,
  publication and I/O: median old dictionary versus native was
  0.014 / 0.013 ms at 100 fragments, 0.339 / 0.120 ms at 1,000,
  and 24.161 / 1.167 ms at 10,000. This measures the accumulator,
  not token-generation rate or whole-turn latency.

No production activation or remote CI. Other checkpoint and archive
coordination still belongs to the transitional Python ResidentHistory.

## 2026-12-06 — Native frozen dialogue archive projection

Implementation 605ef3b6. The compact archive reader consumes the exact
immutable frozen source pin and emits only visible dialogue row facts.
It no longer calls the Python L1TurnIR/materialize compatibility reader
when the current native frozen source is bound. Typed conversation
provenance, merged interjection members, delivered replies associated
with the captured cut, legacy assistant text and historical tool preview
facts are projected directly by C++. Reasoning, replay, arguments,
structured outputs, injected context and active R are excluded. The
same existing archive boundary removes external snapshot hints, applies
credential redaction, deduplicates and sorts rows before staging; no
raw native projection is persisted. No archive commit, recovery effect
or state topology was changed. Reset/reconciliation of the persisted
legacy payload still uses the portable record reader.

Exact native extension rebuilt at 605ef3b6 (includes the unrelated
830aea30 file-owner commit). Focused checks only, per the requested
stage-based verification cadence:
- Native frozen archive and two related frozen pin/alias regressions:
  5 passed, 33 deselected. The new fixture compares rows with the
  portable projection, tests both historic snapshot hint formats,
  credential masking, merged/legacy interjections and absence of
  unwritten/internal content. It forbids materialization and reads the
  immutable pin on an archive worker after the source table is reset.
- Focused portable archive/redaction/partial-stream: 4 passed,
  27 deselected. Mypy 116 files clean.
Full independent resident, CI, formal and memory gates remain deferred
to the appropriate major-stage exit, not reported as passing here.
No production activation or remote CI.

## 2026-12-06 — Complete native memory snapshot DTO export

Implementation 49d0a5d7. Full MemoryRuntimeStatePort snapshots now
use the existing C++ checkpoint owner with an empty prior cursor when
the native L1 table is selected. This is the same typed complete
capture used by the incremental journal, not a new table or an
independent authority. The Portal MessagePack receipt is converted
directly to the established legacy-shaped snapshot DTO, checking
complete extent, identity and order. Partial/mismatched receipts
are refused. Native capture errors are never converted into portable
reads. Portable table snapshot behavior remains unchanged.

Focused checks against Python source 49d0a5d7 and existing exact
native extension 605ef3b6 (the only intervening C++ change is in the
unrelated file mutation service; no rebuild required for this
Python-only integration):
- 6 passed, no skips: new full-capture Unicode/embedded-NUL, nested
  owner metadata, streamed draft, empty, repeat and mutated receipt
  cases; existing cold snapshot/restore, model effort and native
  delta/portable checkpoint parity cases.
- The new differential test forbids both NativeTurnTable.get and
  Python message_to_payload during a complete native export.
- Mypy 116 files clean. Import-boundary check remains blocked by
  the previously recorded file_edit/native_file_text cycle; three
  other checks passed. No new file-module changes were made here.

The separate archive reader for persisted payloads, durable snapshot
reference coordination and restore codecs still need their own
migration work. This is a complete data export, not a claim that
the whole checkpoint coordinator has moved. No topology change,
full-stage rerun or production activation.

## 2026-12-06 — Same-capture native archive and checkpoint facts

Implementation cf4bf5af; test-only presentation correction 7399b6cd.
The archive boundaries (compact, archive reconciliation, and pre-reset
archive staging) now consume a complete checkpoint and detached visible
archive facts from one Native History Owner call. Frozen L and full
checkpoint projection use one C++ record projector. There is no
Python-to-C++ re-encoding of the saved DTO and no Python message IR
reconstruction for the archive's live record keys or staged rows.
The original shared masking/redaction and archive commit/reconciliation
rules remain intact. Snapshot-reference ownership and restore code
were not changed.

Recovery and archive outcomes stay separate: an invalid archive ledger
does not prevent publishing an otherwise valid recovery checkpoint;
the archive remains degraded and the original redacted error surface
is retained. Pre-reset archive refusal still prevents staging/reset.
No state topology was changed.

Exact native image rebuilt at cf4bf5af; detached Python source advanced
to 7399b6cd (test-only).
- Focused native archive capture, frozen archive, complete checkpoint:
  8 passed, no skips. The new tests forbid Python IR materialization,
  verify byte-value checkpoint/portable archive parity, and independently
  check a malformed archive ledger preserves the complete checkpoint.
- Focused portable archive/error/reset/redaction regressions: 5 passed,
  27 deselected. Mypy 116 files clean.
- Nine interleaved trials of complete snapshot plus final redacted
  archive rows, both using the native snapshot owner. Median at 100
  synthetic two-message turns: previous 7.536 ms, same-capture 6.955 ms;
  at 1,000: 76.337 vs 72.091 ms. This is only a modest component gain,
  not whole-turn performance; Python final masking and full snapshot
  serialization remain. Archive reconciliation no longer reconstructs
  IR from the raw snapshot.

Full stage gates deferred as requested. No production deployment or
remote CI. The remaining Python coordinator, archive filesystem owner,
and unrelated runtime owners are not declared migrated.

## 2026-12-06 — Configured model effort on the native settings owner

Implementation 9d9eab0b. Strict native model preference resolution no
longer composes separate Python repository get/policy/set operations
for an ordinary configured-effort lookup. The existing ModelHost FF
lane receives a typed Portal value containing declared and strategy-
allowed levels, reads the existing SQLite setting, invokes the same
native effort resolver and, only if requested/needed, repairs the
default through the existing compare-and-set batch transaction.
Concurrent external changes cannot be silently overwritten. A read-
only lookup never writes. Invalid UTF-8 or a storage refusal is an
explicit typed failure, distinct from a rejected model declaration.
A plugin's explicitly staged settings batch retains its local overlay
and uses the same native policy without an independent commit.
No model/auth/transport submission or execution behavior changed.

The strategy vocabulary lookup still uses the existing bound model
policy API, not a new Python rule table. This migrates the configured
preference operation, not the entire Python LLMRuntime owner.

Exact native model host ABI 87 and CPython extension rebuilt at
9d9eab0b; actual model host compiled in the exception-disabled
configuration. Focused checks only:
- 7 passed, no skips (new configured-effort tests and existing native
  settings transaction/bootstrap tests). Real SQLite fixtures verify
  read-only/default repair, case/Unicode whitespace parity, malformed
  text refusal, storage rollback, staged settings and strict runtime
  preference lookup with split repository calls forbidden.
- Mypy 116 sources clean.
- Nine interleaved trials of 2,000 already-persisted preference reads
  using the real native store and strategy-independent vocabulary:
  previous 34.200 ms versus combined 33.791 ms median. This is a
  modest component gain; the main benefit is explicit single-owner
  transaction and one typed receipt.

No new state topology, full-stage rerun, production deployment or
remote CI.

## 2026-12-06 — Native typed model assembly descriptor admission

Implementation 64008d65, defensive wire-value check 1eef0984.
Common descriptor admission for effort vocabulary, declared chronological
transition relation, cache mode and auxiliary route now lives on the
native ModelHost FF owner lane. The selected assembly SO still owns
model-specific decisions. The host extracts strong typed effort values
from the existing wire descriptor once, validates the complete generic
contract, and returns an immutable DTO; Python no longer validates the
vocabulary or relation or interprets route legality. Invalid descriptor
facts are never cached as valid. Invalid/nonfinite wire JSON and invalid
UTF-8 are refused before serializing the exception-disabled value;
failure clears unusable options and typed fields. The old raw host call
remains ABI-compatible but is not called by the current Python facade;
the typed contract uses an additive host symbol, so the assembly/shape
ABI remains unchanged. No provider access or generation behavior changed.

Exact model host, Portal extension and test fixture assembly rebuilt
at 1eef0984. Focused checks only:
- 33 passed, no skips: current model thinking policy against the
  portable oracle, selected image policy, strict configured-effort
  integration, and an actual test-only assembly with malformed
  vocabulary, transition, route, mode, nonfinite, and UTF-8 cases.
  The valid descriptor preserves ordering and typed values, and is
  retained only after successful admission.
- Mypy 116 sources clean; actual model host uses its existing
  exception-disabled build.
No new state topology, whole-stage acceptance or production activation.

## 2026-12-06 — Eliminate repeat sealed endpoint policy serialization

Implementation 02df8068 (Python facade only; actual policy authority
remains the native model owner introduced in 64008d65 / 1eef0984).
Normal bound policy reads reuse one precomputed command for the exact
sealed endpoint, assembly and limits. Only an actual request cache
overlay is canonicalized on a warm lookup; the full sealed capability
map is no longer thawed or serialized. On a cold overlay lookup the
same detached canonical bytes supply both its index and the native
command, so a caller mutation cannot misbind a cached descriptor.
There remains one policy DTO cache; the bounded secondary index holds
only command keys and the exact immutable spec. Existing generation
clear/retirement discards the corresponding retained keys. Unknown or
unsealed endpoint values fail explicitly. No new policy interpretation
or provider operation is introduced.

Python source 02df8068 verified with exact existing native image
1eef0984; no C++ changes in between, no rebuild needed.
- Focused bound-cache, selected image and strict configured-effort:
  5 passed, no skips. Tests forbid full capability serialization on
  warm reads and cover distinct overlays, mutation during capture,
  resealed endpoint identity, limits, and generation invalidation.
- Mypy 116 files clean.
- Seven interleaved trials of 3,000 real warm policy lookups, excluding
  any upstream generation, medians: small capabilities 78.561 -> 3.257
  ms (no overlay), 77.975 -> 10.173 ms (overlay); nested 40-row
  extension 270.446 -> 3.669 ms (no overlay), 271.209 -> 10.418 ms
  (overlay). This is the eliminated facade serialization/lookup cost,
  not a whole-turn performance claim.

No state topology change, full-stage test or production activation.

## 2026-12-06 — Batched native configured effort snapshot

Implementation 55050ce8. Strict native turn settings snapshot now
sends an ordered inventory of declared and model-image-allowed
effort values through one typed Portal/FF call. Native owner resolves
each stored preference with its existing default-repair/CAS contract,
stops at the first refusal and retains preceding successful repairs.
The explicitly staged plugin settings transaction continues using its
own overlay instead of committing a separate batch. Python assembles
only the returned detached settings map. This removes the per-endpoint
FF receipt sequence; active model refresh and cache-policy DTO
composition remain separate work.

The integrated build at 55050ce8 was refused by the unrelated
f3abec67 File Helper Portal binding (file_registry_helper_claim
signature/converter), not by this settings operation. To avoid changing
that parallel work, tested an exact detached integration of 55050ce8
on the previous verified 02df8068 baseline: 938b7dd7. That artifact
successfully rebuilt the actual exception-disabled model host and
Portal extension. An intervening other-worker fix 3f6088af exists,
but the integrated branch was not rebuilt/claimed accepted here.
- Focused native batch and single-effort regression: 6 passed,
  no skips. Real SQLite tests cover ordered defaults, read-only
  requests, stop on invalid declaration or malformed stored text,
  preservation of committed prefix, staged transaction, and strict
  runtime's actual settings snapshot (one batch; split setting
  reads/writes forbidden).
- Mypy 116 sources clean.
- Seven interleaved trials, 200 snapshots of already-persisted effort
  values, previous per-endpoint native calls versus one batch:
  4 endpoints 13.762 -> 9.169 ms; 20 endpoints 70.891 -> 42.342 ms;
  64 endpoints 233.229 -> 130.930 ms. This measures only the settings
  inventory, not whole-turn performance.

No new state topology, full-stage gate or production activation.

## 2026-12-06 — Single admitted-effort capture per turn settings snapshot

Implementation 59a8d1bc. The strict native facade no longer resolves
the admitted model's configured effort separately immediately before
the existing native effort inventory batch. Observe the configured
selection without performing a handoff, process the admitted endpoint
first in the batch (retaining the preceding default-repair order),
return the map in original catalogue order, and publish the active
effort from the successful batch result. Explicit refresh and initial
selection retain their original control path. If a later preference
is refused, the already committed default repairs remain, but no
partial in-memory effort snapshot is published.

- Tested exact isolated Python source b5f511e8 on the previously
  verified native artifact 938b7dd7; no native source change in this
  cut. Nine focused tests passed without skips: native effort batch,
  single native effort settings owner, actual SQLite selection and
  portable turn settings snapshots. The actual strict runtime fixture
  forbids split effort operations and credential I/O, checks active-first
  repair, observes external selection without changing the admitted ID,
  and verifies a malformed later row refuses the snapshot.
- Mypy 116 sources clean.
- Eliminates one configured-effort owner receipt and duplicate active
  policy lookup per ordinary native turn settings snapshot. No latency
  extrapolation, whole-stage acceptance, or activation. The Python
  cache-policy composition and remaining LLMRuntime authority are still
  migration debt.

## 2026-12-06 — Shared native resident snapshot header validation

Implementation 0546530e. Native resident snapshot manifest now exposes
a read-only typed Portal header command. The command carries only the
small outer header with a module-shape marker and optional expected
identity, never module payloads. Both the mapped journal and the native
manifest use the same strict C++ identity predicate and bounded
MessagePack reader. Unknown/missing fields, invalid UTF-8 and blank
identity, invalid version/sequence/fence, non-object modules, duplicate
wire keys, and changed expected identity refuse explicitly. The strict
native coordinator no longer invokes the portable coercing header
validator, and a missing native contract fails at composition.
Legacy portable snapshot validation remains unchanged; the native
coordinator now applies the already-existing native disk header contract,
rather than coercing corrupt header values. Module/schema validation
remains before any payload callback. No payload codec or restore
installation behavior was changed.

Exact isolated integration on b5f511e8: 2bd7430b. The actual Native
extension and manifest library were rebuilt; the manifest target and
standalone driver compile without exceptions. This isolated image does
not include the parallel file-helper changes, so integrated branch
acceptance is not claimed.
- 24 focused pytest cases passed, no skips: native manifest and actual
  Portal strict header fixtures, runtime state and resident checkpoint,
  native journal validation, portable/native disk parity and explicit
  legacy import, native profile. Tests forbid portable header validation
  on the native path and verify an opaque module payload is not serialized
  into the header. They cover zero and maximal unsigned sequence,
  invalid shape, truncation, duplicate keys and identity mismatch.
- Manifest standalone CTest passed; Valgrind: zero remaining heap
  blocks, zero memory errors. Mypy 116 sources clean.
- This is migration of a data validation authority, not a performance
  optimization. Python module preparation/coordination remains debt.
  No new state topology or full-stage acceptance, no production deployment.

## 2026-12-06 — Native memory checkpoint metadata codec

Implementation 3c9704c8. The native L1 composition now binds a
value-only checkpoint metadata codec at bootstrap. It validates the
memory payload's outer field inventory and decodes context epoch,
background handoff identities and the durable compaction receipt map
into detached typed values through Portal. No L1/L2 content or history
root payload enters the codec. The existing portable decoder remains
for the portable composition; a missing native metadata contract
fails at selection rather than falling back. Genuine historical
defaults (absent/null epoch and receipt map, missing optional receipt
strings, default cleanup status) are preserved, including Unicode
identity trimming. Native wire integers and strings are strict, not
coerced from malformed values. A refused map returns no partial receipt
values. No compaction, restore installation, background execution or
history replay behavior was changed.

Exact isolated integration 1d2a64ce on 2bd7430b; rebuilt native
extension and exception-disabled persistence library and driver.
Parallel file-helper changes were not included in that artifact.
- 41 focused pytest cases passed, without skips: new metadata codec
  and actual native memory state port fixtures, manifest, native
  profile, runtime state and checkpoint, same-capture archive and
  explicit legacy journal import. Tests forbid the portable metadata
  decoder, check old defaults and valid Unicode/uint64 data against
  its independent values, reject malformed records before history
  materialization, and prove duplicate or truncated wire refusal and
  absence of a partial receipt.
- Standalone CTest passed; Valgrind: zero live blocks and zero memory
  errors. Mypy 116 configured sources plus explicit new codec passed.
- Actual native bootstrap wiring is present but full resident
  composition/dogfood is not claimed by these focused tests.
  Memory payload construction, remaining L1/L2/role restore codecs
  and live MemoryService authority remain migration debt.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-06 — Retired L2 checkpoint projection

Implementation f27130e4. The native resident composition without
an L2 store or role recall ledger binds the retired-projection
metadata contract. Restoring historical L2 snapshots now validates
the detached entry identity/payload-shape facts, top-of-mind
references, heat identity/enum/integer facts, and explicit role
references in C++. Old title/body/nested payload values are not
copied through Portal and are not used to construct L2Entry or
HeatState. The retired projection produces no runtime L2/role
objects. Existing L1 and context epoch facts are preserved; a
subsequent native snapshot contains no retired L2 fields.
The portable projection decoder and the role ledger migration
remain unchanged. The retired contract cannot be bound to a
service that actually owns L2 or a role ledger. Legitimate legacy
wire data remains accepted; malformed scalar/container types are
refused instead of coerced. The resident was already discarding
the retired L2 projection, so this removes transient allocations,
not durable information from an active owner.

Exact isolated integration 8fec802f on 1d2a64ce, rebuilt actual
native extension, exception-disabled metadata library and driver.
Parallel file-helper changes are not included in that artifact.
- 51 focused pytest cases passed, no skips: actual native memory
  state port and legacy generated L2 snapshot, ref refusal before
  history decode, opaque discarded content, portable role import,
  native manifest, resident checkpoint and same-capture archive.
  The initial fixture used len(L1TurnStore), which is not a
  supported accessor; corrected it to inspect the existing turns
  tuple and reran the entire focused group.
- CTest passed; Valgrind zero live blocks and zero errors. Mypy
  116 configured sources plus explicit metadata codec clean.
- Seven interleaved trials of cold synthetic metadata/projection
  decoding (no L1, I/O or model work), medians in ms per capture:
  10 L2 rows 0.0355 -> 0.0207; 100 rows 0.3290 -> 0.1973;
  1,000 rows 3.3317 -> 1.9918. This is the eliminated retired
  projection materialization, not a whole-restore or turn result.

No state topology change, full-stage acceptance, remote CI or activation.

## 2026-12-06 — Same-capture archive summary index

Implementation 3f82fabc. Native History Owner's complete archive
capture now includes the detached set of stored compact operation
identities, collected while projecting the same visible history
span into archive rows. No additional history traversal is added
to ordinary checkpoint or frozen archive staging. The archive
reconciliation receives both detached facts from that capture and
never rescans L1 for summary metadata. A missing/malformed native
index is a refusal; the selected native L1 factory requires receipt
version 2 at binding. The portable archive path retains its existing
scan. No archive publication or retirement rules, redaction, or
recovery installation behavior changed.

Malformed summary provenance fails the archive projection without
invalidating the complete checkpoint; non-string scalar identities
cannot match a string outbox operation. A normal frozen archive
projection is still independent of these summary facts.

Exact isolated integration eb201ae0 on 8fec802f, rebuilt actual
native Portal extension. Parallel file-helper changes are not
included in this image.
- 46 focused native archive, frozen archive, metadata and profile
  cases passed, no skips. The new integration fixture stages a
  real encrypted archive batch, verifies the native summary identity
  and redacted row parity, makes L1 deliberately opaque, then
  reconciles and verifies the archived row. Malformed summary values
  preserve the valid complete checkpoint; old/missing receipt
  contracts refuse at binding.
- Six focused portable archive/redaction/reset regressions passed
  (25 deselected). Mypy 116 configured sources clean.
- The additional Python complete L1 summary scan is gone on this
  native archive path; no whole-restore latency or memory claim.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-06 — Native archive reconciliation classification

Implementation a2685d97. Native resident composition binds the archive
classification contract once. Authenticated outbox batches contribute
only their detached source/target/operation identities, kind/state and
message IDs; the live identity set and compact summary index come from
the same saved snapshot. C++ owns the static committed/coverage/overlap
classification and stable committed-first order. It returns a typed
decision for each input index; the existing archive writer consumes
those decisions in order, including its separate disk-presence check
for unknown coverage. No body, path or filesystem authority crosses the
classification contract. Portable classification remains the existing
set semantics. No new state machine, persistence state transition,
redaction, archive-effect or recovery installation behavior introduced.

Exact isolated integration 1f16e1d0 on eb201ae0; actual extension and
exception-disabled persistence library/driver rebuilt. Parallel
file-helper changes are not part of this artifact.
- 43 focused pytest cases passed, no skips: native plan vs portable
  set semantics over 300 deterministic randomized inventories,
  exact order/coverage/overlap, real encrypted archive staging and
  reconciliation, unknown coverage refusal with staged data intact,
  archive checkpoint, frozen archive, archive transactions and daily
  dialogue journal. Native tests forbid portable classification and
  include opaque body values that never cross Portal.
- Standalone CTest passed; Valgrind zero live blocks and zero memory
  errors. Mypy 116 configured sources plus explicit adapter clean.
- Seven interleaved trials with 20 archive rows per batch, median
  ms per classification including the Python/Portal DTO boundary:
  10 batches 0.0170 -> 0.0217; 100 batches 0.2015 -> 0.2409;
  1,000 batches 2.0911 -> 2.2464. This isolated cold component is
  slightly slower while Python retains the adapter; this is a
  domain-ownership change, not a performance improvement. Archive
  IO, encryption and install/lifecycle authority remain outside
  this pure contract.

No full-stage gate, remote CI or production activation.

## 2026-12-06 — Native authenticated archive inventory admission

Implementation 15ed2893. The native archive contract now validates
the authenticated outbox's batch/record shape, operation filename
digest (existing SHA-256 UTF-8 identity), kind/state and source
identity before classification. The Portal converter reads only
those identity fields, not record content; no Python object is
retained after conversion. The actual reconcile path supplies one
complete authenticated inventory and receives the typed ordered
classification in one call. Admitted identities flow directly to
the native planner rather than returning to Python and crossing
Portal again. Single-batch reads used by existing outbox operations
use the same native predicate. A malformed inventory returns no
partial decisions, before any archive filesystem effects. The
physical path confinement check, outer envelope/authentication,
encryption, publication and existing failure rules are unchanged.
Portable batch validation and classification remain independent.
The native binding refuses missing admission/bulk contracts.

Exact isolated integration 98ca721a on 1f16e1d0: actual extension and
exception-disabled persistence library/driver rebuilt. Parallel
file-helper changes are not included in this artifact.
- 57 focused pytest cases passed, no skips: old set semantics vs
  admitted and bulk native plans in 300 randomized cases, UTF-8
  filename/identity (including embedded NUL) parity, malformed
  batch/record and wrong authenticated filename, no partial bulk
  classification, real isolated archive reconciliation, frozen rows,
  archive transaction and daily journal regression. The native
  reconciliation fixture forbids per-batch admission, split native
  planning and portable classification.
- Standalone CTest passed; Valgrind zero live blocks and zero memory
  errors. Mypy 116 configured sources and explicit adapter clean.
- Seven interleaved synthetic cold trials, 20 rows per batch,
  ms per admission+classification (excluding decrypt and disk):
  portable / split native / final bulk native:
  10 batches 0.0364 / 0.0476 / 0.0344;
  100 batches 0.3799 / 0.5094 / 0.3852;
  1,000 batches 3.9270 / 4.9803 / 4.7121.
  Bulk removes the intermediate DTO round-trip, approximately
  matches the small portable cases and remains slower on the
  artificial 20,000-row case. No end-to-end speed claim.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-06 — Direct native archive checkpoint persistence

Implementation d08fed43. With the existing native history+journal
composition selected, compact and archive-reconcile checkpoints
now pass the complete native packed capture directly to the
existing mapped journal owner, along with the small memory shell.
The same capture supplies detached archive rows, summary index and
reference facts. There is no Python full L1 unpack, IR reconstruction,
reference rescan or full Python snapshot repack on this path.
Normal checkpoint reference/commit behavior remains unchanged.
A refused archive projection still saves the valid recovery point
and reports degraded archive status independently. Portable saves
and the separate full pre-reset rollback snapshot remain unchanged.
The native complete save acknowledges the actual history cursor,
so a following ordinary unchanged checkpoint sends zero changed
records rather than discarding the cursor as the old full-save path did.

Exact isolated Python integration cbe327b1 using the existing native
artifact 98ca721a; no native source changes in this cut. Parallel
file-helper changes were not included in that artifact.
- 49 focused pytest cases passed, no skips: actual synchronous and
  asynchronous native mapped journal saves, staged archive publication
  using the packed capture's summary/row facts, persisted payload parity,
  the next delta's zero changed records, detached ref parity, preserved
  recovery data on archive refusal, native archive/manifest and
  legacy/archive transaction regressions. Fixtures forbid Python full
  capture unpack, reference re-read and the old snapshot save operation.
- Mypy 116 configured sources clean.
- Seven interleaved trials of full capture plus reference DTO
  extraction on the same native table, 2 text messages per turn
  (excluding storage I/O, redaction and provider work), median ms:
  100 turns 3.0318 -> 1.7399; 1,000 turns 35.7858 -> 22.3077.
  This is eliminated local materialization, not whole-turn time.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-06 — Revision-bound archive checkpoint capture

Implementation b18a9a14. Archive checkpoint capture now consumes the
mapped journal's acknowledged history cursor through the same typed
Portal contract as ordinary checkpoint export. Its recovery bytes
contain only changed turn values, while visible archive rows and
summary IDs still describe the complete current history from the
same owner call. The existing complete DTO/pre-reset path explicitly
uses the empty cursor. Native L1 composition requires the v3 archive
receipt; older/missing signatures cannot fall back. Journal partial
capture admission, stale/uncertain handling and archive publication
rules remain unchanged.

Exact isolated integration 63a59517 on cbe327b1; rebuilt the actual
native extension. Parallel file-helper changes are not included.
- 40 focused pytest cases passed, no skips: synchronous/asynchronous
  native archive saves with a real staged archive, full initial
  capture, one new turn on the next archive, zero changed turns
  on the following archive and round; complete visible IDs on every
  archive capture; persisted payload/ref parity, archive refusal,
  native/frozen archive and existing stale/incomplete journal checks.
- Mypy 116 sources clean.
- Seven interleaved trials on 2-message synthetic text turns,
  full vs unchanged delta archive capture including the identical
  full visible archive projection but excluding disk and redaction:
  100 turns 212,407 -> 1,227 recovery bytes, 1.7347 -> 1.0415 ms;
  1,000 turns 2,129,225 -> 17,063 recovery bytes,
  21.3853 -> 12.8507 ms. These are recovery payload sizes, not
  total archive row bytes. The complete visible archive projection
  still enumerates history at this cold boundary.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-06 — Identity-only archive reconciliation projection

Implementation fb11b9d9. Native journal archive saves now select the
identity-index mode of the same native archive projector. The shared
visibility predicate emits first-occurrence message IDs and legacy
timestamp comparison facts; lazy full-row producers are not called
in index mode. Thus no visible dialogue body or preview-hint text is
copied into the reconciliation receipt, decoded as Python archive
rows, or redacted merely to derive keys. The same full current compact
summary index and revision-bound recovery capture are retained.
Full-row mode still uses the existing privacy/redaction boundary
for actual archival content and pre-reset staging. The legacy
timestamp comparability check (including duplicate-first behavior)
is preserved on the small index. Malformed relevant projection
data still refuses archive reconciliation independently of storage.
Native L1 binding requires the v4 archive receipt.

Exact isolated integration a327958c on 63a59517; actual native
extension rebuilt. Parallel file-helper changes are not included.
- 71 focused pytest cases passed, no skips: full native/frozen
  archive vs identity projection over legacy, tracked, interjection,
  reply, preview and right-side records; duplicate IDs and mixed
  legacy timestamps; real native mapped archive saves, existing
  archive transactions, journal cursor validation and daily history.
  The native save fixture forbids full-history materialization and
  full-row redaction on the index-only path.
- Mypy 116 sources clean.
- Seven interleaved trials with unchanged recovery cursor, 2 synthetic
  visible text messages per turn (about 1 KiB each), full archive
  rows plus redaction/key extraction vs identity index:
  100 turns: row/index JSON bytes 203,461 -> 2,581,
  median 20.7132 -> 0.2070 ms;
  1,000 turns: 2,038,561 -> 27,781 bytes,
  median 203.3621 -> 2.4556 ms.
  This measures archive-key projection, not provider, disk or
  whole-turn performance. An index traversal remains.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-06 — Revision-owned archive identity caches

Implementation 2b5e998a. An archive identity index is now a lazy
derived cache owned by its native history record, keyed by the same
exact record token as the existing checkpoint data. It retains only
typed identities, legacy timestamp facts and compact operation IDs,
not dialogue text or another history. Index capture reprojects only
new or changed record tokens, then recomposes global first-occurrence
order from cached facts. Replacement, streamed draft revision and
record retirement cannot reuse an old revision index. Failed
projection never publishes a successful cache entry. Full archive
content projection and redaction remain unchanged. The v5 typed
receipt includes the actual projected/reused record counts; the
facade verifies these account for the entire captured inventory.

Exact isolated integration 89ba3edc on a327958c; actual native
extension rebuilt. Parallel file-helper changes are not included.
- 89 focused tests passed, no skips: native archive/index and
  frozen archive, actual blocking/async journal with initial 3/0
  projected/reused, one append 1/3, unchanged 0/4, exact same-ID
  replacement and streamed draft invalidation, duplicate and
  legacy timestamp parity, journal stale capture, native profile,
  memory metadata and portable archive transactions.
- Mypy 116 sources clean.
- Seven synthetic trials, 2 visible text messages per turn,
  already-acknowledged recovery cursor, cold index construction
  vs warm reuse: 100 turns 0.2599 -> 0.1832 ms; 1,000 turns
  3.0215 -> 2.0066 ms. The previous uncached identity projection
  measured 0.2070/2.4556 ms in the preceding cut. Building the
  derived cache adds a cold cost, while warm captures no longer
  visit unchanged message IR. Global identity merge/serialization
  remains proportional to the detached index; no whole-stage
  memory or latency claim.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-06 — Exact merged archive index reuse

Implementation f536fcc2. The native history owner retains at most one
detached, merged archive identity index. Reuse requires exact equality
of the current ordered record identities and revision tokens, independent
of the caller's recovery cursor. On a hit, neither per-record facts nor the
global first-occurrence merge and JSON serialization run again. Recovery
capture and its byte/reference bounds are still checked on each call.
The additional cache has a 4 MiB accounting budget (encoded index,
record keys, compact IDs and container element sizes); oversized indices
remain valid but are not retained. It contains no dialogue bodies,
projection pins or secondary authority. A changed inventory invalidates
the merge before projection; failed projections never publish a hit.
Full-row capture remains unchanged. The typed v6 receipt reports actual
merge reuse alongside per-record counts.

Exact isolated integration 6ed2b1a5 on 89ba3edc; actual native extension
rebuilt. Concurrent file-helper changes are not included.
- 125 focused pytest cases passed without skips: native archive/index
  and frozen projection, identical inventory with different recovery
  cursor, same-ID replacement, draft revision, empty replacement,
  malformed changed revision, oversized cache exclusion, archive
  planning/transactions, mapped journal, checkpoint metadata and
  daily conversation history.
- Mypy 116 sources clean.
- Seven paired trials (two synthetic visible text messages per turn,
  approximately 1 KiB each, already acknowledged recovery cursor):
  100 turns cold 0.2677 ms, exact merge hit 0.1300 ms;
  1,000 turns cold 2.7367 ms, exact merge hit 1.2572 ms.
  The preceding revision-cache cut measured warm 0.1832/2.0066 ms in
  its separate trials. This is detached archive capture including
  the existing recovery delta and facade decode, not total turn latency.

No new state topology, full-stage gate, remote CI or activation.

## 2026-12-07 — Native passive prompt text rendering

Implementation 28830639 and Unicode edge-scalar trim 334af0f7.
The existing prompt layout now owns user-context text placement, the
system-reminder and attributed runtime-reminder/context-update wrappers,
attribute-label normalization and exact Unicode whitespace trimming.
The Portal contract transfers owning string/boolean values and receives
detached text parts; authored guidance, plugin payloads, text projection
callbacks and opaque non-text content remain unchanged. The native
facade requires the versioned text-render contract at composition, rather
than falling back to the portable formatter during a request. No changes
to tool routes, remote execution, authorization or runtime state topology.

Exact isolated integration 79938631 on 3e98cf9a / 6ed2b1a5. The native
extension and standalone exception-disabled layout driver were rebuilt;
unrelated parallel file-dispatch changes are not in this image. The
changed lines of shared integration files match the development commit.
- 69 focused pytest cases passed without skips, covering portable/native
  prompt output, failure scalar fidelity, user-context/reminder text,
  blank and raw content, attached parts, embedded NUL, all Python
  whitespace code points, missing native contract and original ordering.
  Tests forbid portable formatter use on the native surface.
- Standalone layout CTest 1/1; Valgrind 0 errors, 0 live blocks.
- Mypy 116 sources clean in the isolated source. The combined development
  tree has 3 unrelated mypy failures in native_logical_state.py and
  native_file_registry.py from the parallel file work; no clean integrated
  claim.
- Seven interleaved trials of 10,000 calls, 256 Unicode body characters:
  portable/native runtime reminder 5.378/7.470 ms, context parts
  14.941/18.369 ms including the Portal edge. Before edge-only trimming,
  native was 12.555/25.220 ms in a separate trial. Ownership moved,
  but this transitional cross-language microbenchmark is still slower
  than Python's specialized string operations; it is not a performance
  win or total-turn measurement. Direct C++ composition remains open.

No new state topology, whole-stage acceptance, remote CI or activation.

## 2026-12-07 — Native passive user document normalization

Implementation f5528560. Normal prompt document assembly no longer uses
the Python adjacent-user merge decision when the native layout is selected.
The v2 text-render contract consumes by-value user text and opaque part
ordinals, returns contiguous source group extents and either merged text
or ordered detached parts. Non-user roles are opaque barriers. The
authoring facade retains original non-user payloads and converts the
opaque part ordinals back to original detached dict copies, checking
receipt extent and part provenance. The existing Unicode whitespace,
historical blank-string truthiness, mixed-part ordering and first-row
metadata semantics are preserved. There is no per-document language
fallback. No tool protocol, transport, privilege or execution change.

Exact isolated integration 055a7429 on 79938631; actual extension and
standalone exception-disabled prompt layout driver rebuilt. Parallel
file-helper changes are excluded from this integration image.
- 72 focused pytest cases passed without skips, including 395 deterministic
  individual document combinations (mixed text and opaque parts, blank
  text, Unicode, non-user barriers, empty input and a 500-part run),
  rejection of foreign part and incomplete receipt, old contract refusal,
  and native prompt wire/text parity with portable formatter/normalizer
  calls forbidden.
- Standalone CTest 1/1; Valgrind 0 errors and 0 live blocks.
- Isolated mypy 116 sources clean.
- Seven interleaved synthetic trials including the Portal edge: four
  one-part documents, 10,000 calls, portable/native 19.116/32.864 ms;
  500 one-part documents, 100 calls, 748.383/31.880 ms. Large adjacent
  part runs avoid the portable repeated full-list copies; small
  inputs still have crossing cost. Neither measures whole-turn latency.

Python still authors prompt fragments and the enclosing canonical request;
the direct native Prompt Owner and the remaining stage gates are open.
No new lifecycle state topology, full-stage gate, remote CI or activation.

## 2026-12-07 — Native write ownership for detached memory checkpoint metadata

Implementation c4843255. The native metadata codec now has a symmetric
typed writer for epoch, background identity values and already-published
compaction receipt records. The normal native history and archive
checkpoint captures carry these owning values, not a second dictionary
serialized into the Python shell. Portal moves the value DTO to the
existing FF storage lane. That lane constructs the corresponding memory
payload once, before its existing snapshot admission/index/delta/commit
flow. A shell containing the same fields is explicitly refused before
publication. The ordinary legacy packed-shell API remains available for
the independent portable data path. Cold detached snapshot export reuses
the same native writer and converts its bounded encoded result for the
external mapping contract. No disk format, archive reconciliation,
compaction decisions, recovery execution or state topology changed.

Exact isolated integration 6637f5b4 on 055a7429; native extension and
exception-disabled standalone resident manifest driver rebuilt. Parallel
file-helper changes remain excluded from this image.
- 116 focused pytest cases passed, no skips, covering native metadata
  export parity including unsigned limits and embedded NUL, actual
  synchronous/asynchronous encrypted journal saves with both normal
  and archive capture, metadata-only delta, unchanged no-op, rebase,
  duplicate-owner refusal without durable publication, old portable
  reader parity, and existing native profile/journal/archive regressions.
  The new journal fixtures prohibit Python metadata dictionary assembly
  and cold export on the native write path.
- Standalone manifest CTest 1/1; Memcheck 0 errors, 0 live blocks.
- Isolated mypy 116 sources clean.
- Seven paired trials of real warm unchanged native journal checkpoints
  (no physical write, one dialogue record): with 100 synthetic receipt
  rows, packed-Python / typed-native median per call 0.8343/0.8089 ms;
  1,000 rows, 9.0944/9.3586 ms. This is a data ownership cut, not an
  overall performance win. The native path avoids the Python metadata
  map serialization but retains typed conversion and the journal's
  existing complete shell comparison.

Stage 4 remains incomplete, including native memory restore/install
ownership and independent resident composition. No whole-stage gate,
remote CI or activation.

## 2026-12-07 — Exact native endpoint catalogue revisions

Implementation 31a6fb06. The existing native SQLite/FF settings owner
now retains a single bounded (4 MiB accounting budget) exact typed
catalogue inventory. It compares all 22 typed storage columns,
including original raw JSON strings, and assigns monotonically unique
revision tokens to changed or unretained rows. The additive typed host
contract returns a complete ordered inventory with raw columns only for
unacknowledged revisions. An oversized row remains readable without
persistent retention. The Python facade verifies receipt identity and
reuses the exact immutable validated endpoint DTO on a hit; it adopts
its new cache only after the complete candidate validates. SQL read and
ordering are still performed on every refresh. Unknown extension JSON
and integer precision, cold validation, external database edits and
portable administration behavior are unchanged. No changes to
credentials, provider access, model strategies or request invocation.

Exact isolated integration 9153dfc4 on 6637f5b4. Actual model host SO,
Portal extension and exception-disabled SQLite settings driver rebuilt.
Parallel file-helper changes are excluded from the integration image.
- 14 focused cases passed without skips: catalogue ordering/identity,
  unchanged warm reads with JSON decoding forbidden, exact raw spelling
  invalidation, changed row and unchanged sibling identities, SQLite
  and malformed JSON refusal without partial resolver publication,
  disable/removal, oversized cache exclusion and duplicate cursor
  refusal; static configured settings/profile regression.
- CTest settings driver 1/1; Memcheck 0 errors, 0 live blocks.
- Isolated mypy 116 sources clean.
- Seven paired trials on unchanged static inventory (each endpoint
  contains 40 nested Unicode extension rows), median elapsed ms per
  actual read with new native host, old raw DTO materialization versus
  revision receipt: 4 endpoints 0.4086/0.0387; 40 endpoints
  3.6083/0.1976; 100 endpoints 9.8203/0.6217.
  This is a cold configuration snapshot refresh, not generation latency.

Static endpoint validation at the cold DTO boundary and the enclosing
LLMRuntime/Prompt/Turn owners are still migration debt. This does not
complete stage 2; no full-stage gate, remote CI or activation.

## 2026-12-07 — Direct native history-root checkpoint facts

Implementation e5b30882. The v2 typed memory-metadata write contract
now includes the complete existing history-root checkpoint stamp and
optional diagnostic-only abandoned-run value. Native history owners
return their already available typed stamp directly, without first
constructing a Python HistoryOwnerState/CutPosition or root dictionary.
A genuinely unattached root remains null. Resident capture attaches the
lazy root once and no longer reads a second disposable owner-state map.
Native journal writes construct all four metadata fields on the existing
FF lane, before the same snapshot index/delta/commit operation. Archive
reconciliation consumes the same incarnation from the acknowledged
capture when the native shell omits the root map; conflicting root
sources refuse explicitly. The cold external mapping and portable disk
schema are unchanged. No restore, compact, execution or state-machine
decisions changed.

Exact isolated integration 28132588 on 9153dfc4; actual native extension
and standalone exception-disabled manifest driver rebuilt. Parallel
file-helper changes remain excluded.
- 152 focused native metadata, archive, journal, native history-cut and
  profile tests passed without skips; an additional 37 resident history
  and runtime-state regressions passed. The native journal tests forbid
  owner-state dictionary and Python native-stamp materialization, cover
  null/attached roots, unsigned fields, abandoned diagnostic roundtrip,
  both archive/nonarchive and blocking/async paths, unchanged no-op,
  rebase and conflicting shell root refusal without publication. The
  actual ResidentHistory archive fixture now covers typed and portable
  metadata paths and verifies the persisted payload against the portable
  reader, including reconciliation with the same incarnation.
- Standalone manifest CTest 1/1; Memcheck 0 errors, 0 live blocks.
- Isolated Mypy 116 sources clean. The architecture import check remains
  blocked by the already recorded unrelated file_edit -> native_file_text
  -> file_edit cycle (3 other checks passed); no clean architecture-suite
  claim. The new checkpoint type reference adds no runtime import edge.

Stage 4 still lacks direct native memory restore/install ownership and
independent composition. No whole-stage gate, remote CI or activation.

## 2026-12-07 — Summary archive references on the owner track

Implementation 2129db85. For the already-recognized text-summary and
native-window record forms, native import moves conversation_history
onto the conversation owner record. Its compact operation identity
is a typed annotation, with the remaining archive fields and
noncanonical legacy values retained losslessly for durable export.
Semantic request encoding does not see the archive reference;
the passive archive projection reads the typed operation identity.
Malformed archive facts still degrade only archive reconciliation,
not the recovery checkpoint. Unclassified summary/message metadata
continues to use its previous admission rules; no new semantic or
execution privileges are introduced.

IR SONAME 29 / model ABI 88. Exact isolated integration 9b1114c8 on
28132588; rebuilt the native extension, native host, IR, all four
shape images, assembly images and relevant exception-disabled drivers
in build/native-cutover-channel-record. Native extension dependencies
resolve libpal_native_ir.so.29 and libpal_native_model_host.so.88 there.
The isolated source excludes concurrent file-helper work.
- 98 focused IR, archive/frozen archive and four-shape L/R projection
  cases passed without skips: typed text/native-window owner roundtrip
  including absent/null/legacy shapes, no semantic reference leakage,
  unclassified input unchanged, byte-identical model wire with/without
  the archive reference, and independent malformed archive refusal.
- 291 SDK and independent offline protocol corpus cases passed.
- Five shape CTests passed; Valgrind Memcheck passed all four actual
  shape DSO load/use/unload tests with error-exitcode enabled and
  definite/indirect loss checked.
- ABI mismatch suite 2/2 using the older control image root for
  incompatible admission; isolated mypy 116 sources clean.

This is one identified owner-only field cut, not retirement of all
message metadata migration debt or completion of stage 1. No new state
topology, full-stage gate, remote CI or activation. Development source
remains in compact format per the user's instruction.

## 2026-12-07 — Eliminate full Python PromptIR on the warm native L1 surface

Implementation 6f3161a5 (Python facade only; no new C++ ABI). The already
admitted warm native L1 path now consumes the existing native layout
and surface receipts directly. It retains ordered section identities
and history-state metadata, materializing authored DTOs only at actual
candidate ordinals. Stable system blocks, frozen summary/recent history,
and history-state-only reminder blocks never become a discarded Python
PromptIR. The existing stable and L/R semantic input is already owned by
native history; the empty Python messages/artifact/normalization path
is bypassed. Plugin authorship, actual candidate text callbacks and
artifact projection remain unchanged. Cold explicit full PromptIR and
failure prompt paths retain their established behavior.

Exact isolated source 2696e006 with existing compiled ABI 88 native
image 9b1114c8 (native code unchanged; no rebuild needed). Parallel
file-helper changes remain excluded.
- 113 focused pytest cases passed, no skips: native layout/text,
  infrastructure, failure scalar fidelity, runtime prompt facts,
  frozen preamble, context lifecycle and prefix stability.
  Warm tests forbid full PromptIR/layout materialization, empty message
  normalization and discarded recent-context rendering; verify exact
  candidate/section/order/history-state parity and invalid-layout
  diagnostics with the full portable/native path.
- Isolated mypy 116 sources clean.
- Seven interleaved component trials with two real candidates and
  otherwise discarded stable/old-history blocks, median full
  materialization / warm receipt: 30 blocks 0.0507/0.0331 ms,
  300 blocks 0.4541/0.2703 ms, 1,000 blocks 1.5053/0.8850 ms.
  Native layout/Portal cost is included; whole-turn/model latency is not.

PromptCompiler still orchestrates the authored contributions and final
request capture in Python. The direct independent Native Prompt/Turn
Owner remains incomplete. No whole-stage gate, remote CI or activation.

## 2026-12-07 — Resident-owned static checkpoint manifest receipt

Implementation d27f9abc. The native checkpoint adapter now binds a resident
`ResidentManifest` Portal owner (capability version 2) instead of a stateless
per-use hash/sort function. The main-lane owner memoizes one successful
compile for exact host and descriptor values (including readable versions,
order and input sequence), with a 64 KiB retention accounting budget.
Valid oversized input still compiles; invalid input is independently refused.
Exact/upgrade stored record validation never uses a previous compile receipt
as proof. Current callback port objects are resolved at the adapter each time;
no callback, payload or cross-lane reference is retained. The stateless
native function is still the common implementation and standalone oracle.
There is no new lifecycle state topology, runtime authorization or disk schema.

Exact isolated integration be54b679 on 2696e006; rebuilt extension and
exception-disabled manifest driver in build/native-cutover-channel-record.
Parallel file-helper changes are not included in that acceptance image.
- 83 focused pytest cases passed without skips: manifest receipt parity,
  stale-port replacement, descriptor mutations including order-only updates,
  unsupported contract, invalid/oversized input, header, checkpoint metadata,
  archive journal and runtime-state regressions.
- Manifest CTest 1/1; Valgrind Memcheck 0 errors and 0 live blocks at exit.
  Isolated mypy 116 sources clean.
- Seven interleaved local component trials (same descriptor inventory in
  each call; input/output Portal conversion included), median original
  stateless call / owner warm call: 4 modules 3.461/0.895 us,
  40 modules 24.339/7.340 us, 100 modules 58.589/17.738 us.
  This measures static manifest compilation only, not checkpoint or turn
  end-to-end latency.

The Python coordinator still collects snapshot payloads from module ports;
this cut does not complete native runtime-state composition or stage 4.
No whole-stage gate, remote CI, human-format release snapshot or activation.

## 2026-12-07 — Text summary document as a physical owner record

Implementation 39de655b. The existing recognized text-summary schema now
imports into a `TextSummaryRecord` with a closed native kind and an opaque
compatibility document containing the four already-local optional fields:
summary, continuity, memory candidates and compaction diagnostics. These
fields and the schema/kind are physically absent from message metadata.
Only the durable compatibility export reconstructs them, preserving values,
absent/null distinctions and nested order/precision. Actual semantic parts,
replay, native-window classification, unknown metadata and unrecognized
summary admission remain unchanged. Native sealing rejects duplicate
summary authority, wrong role/type and unknown owner document fields.
The record/frozen-record comparison now includes both summary documents and
the earlier detached archive reference; model equality excludes both.
No new runtime state transition or execution policy is introduced.

IR SONAME 30 / model ABI 89. Exact isolated integration 99669f8b on
be54b679; rebuilt native extension, model host, IR, four shape images,
standard and fixture assembly images, and focused exception-disabled drivers
in build/native-cutover-channel-record. Verified live extension dependencies
resolve the new SONAMEs. Parallel file-helper changes remain excluded.
- 121 focused pytest cases passed without skips (73 native IR, four actual
  shape detached wire cache, 40 archive/frozen archive/manifest/ABI,
  four restored prefix comparisons). Tests inspect physical owner storage,
  reject conflicting native record construction, verify unknown fields do
  not acquire local classification, compare exact wire bytes across all
  four shapes and read the packed checkpoint with the portable reader.
  The incompatible-image test initially selected a shape-only build without
  the required assembly images; rerun with the complete older
  native-cutover-interjection control root passed both ABI cases.
- Separate pinned SDK and independent offline shape corpus: 291 passed.
- Five shape CTests and one native turn-table CTest passed. Memcheck on
  four actually loaded shape DSOs and the table driver reported zero
  errors and zero definite/indirect leaks (reachable allocations at exit:
  5,582 bytes per shape driver and 200 bytes for the table driver).
- Isolated mypy 116 sources clean.

The recorded text-summary owner separation is not a claim of fully
retired message metadata or Python owners. No whole-stage gate, remote CI,
human-format release snapshot or activation.

## 2026-12-07 — Archive batches use receipts, not a historical dedup table

Implementation 2812e430 follows the user's clarification: a failed daily
archive write is an unfinished task, not an instruction to regenerate or
re-deduplicate L. After the explicit legacy layout migration, new native
archive tasks carry a versioned immutable range plan in the existing
encrypted outbox. Day/offset/file identity, bounded preceding-byte anchor
and content digest are durable before any native publication. The actual
redacted records remain the only durable body copy. Native publication
verifies the already-present exact prefix, appends only the missing
suffix, and acknowledges only synchronized complete ranges. Earlier
reappearing receipts can verify their own range without modifying or
adopting later bytes. Unknown/failed writes leave the same task pending;
conflicts preserve evidence. A small per-day file-boundary cursor avoids
old message parsing on warm append across restarts. Its value is a cold
validation hint, not commit authority. Earlier batches, initial layout
migration and late-cancelled ownership verification retain explicit cold
compatibility paths. The existing Python encrypted-outbox orchestration,
timezone/legacy codec and offloaded archive caller remain migration debt.
No new native state topology, tool behavior or access authority changed.

Exact isolated integration 46e87461 on 99669f8b; actual extension and
exception-disabled archive range driver rebuilt in
build/native-cutover-channel-record. Existing IR 30/model ABI 89 unchanged.
Parallel file-helper changes remain excluded.
- 92 focused pytest cases passed without skips (daily archive, old crash
  transactions, native range receipts, archive planner, checkpoint/archive,
  and resident manifest). New regressions forbid historical dedup and warm
  old-day scanning, test partial multiday writes, restart, plan fsync refusal
  before any write, cursor failure, uncertain retirement, older receipt
  reappearance with later bytes, and preservation of malformed evidence.
- Archive range and manifest CTests 2/2. Valgrind Memcheck on the archive
  range driver: zero errors and zero live blocks. Isolated mypy 116 sources
  clean.
- Formal inventory and generated-relation check passed. Actual pinned TLC
  ran ArchiveRangeReceipt (256 generated / 53 distinct states, no error),
  and both expected counterexamples: EarlyRetire violates NoLostTask;
  BlindRetry violates NoDuplicates. This is a bounded two-task/two-day
  durable receipt model, not proof of arbitrary external filesystem edits.

No whole-stage gate, remote CI, human-format branch or activation.

## 2026-12-07 — One native receipt for the entire archive task

Implementation e4150fe7. The selected native range writer (capability 2)
now submits the ordered per-date partitions of one immutable outbox task
through one Portal value. C++ validates every digest and the partition
order before file effects, holds one native archive directory fence,
performs the range writes and atomically synchronizes the existing day
cursor schema. The returned batch receipt contains the joined ordinal
prefix and an explicit failing stage/index/extent/cleanup. An already
complete range with a failed cursor receipt remains the same pending
batch; retry joins it with zero append bytes. Old reappearing ranges do
not adopt later cursor state. Native probe reads and compares the small
cursor directly; Python performs cold old-day format validation only
when the native receipt requires it. No new durable body copy, per-day
Python append/digest/JSON cursor I/O, or native lifecycle topology.
The Python encrypted outbox and its existing offloaded reconciliation
caller remain; no extra blocking FF worker was introduced merely to
move a synchronous file operation onto another thread.

Exact isolated integration cee280cb on 46e87461; extension and archive
range exception-disabled driver rebuilt in build/native-cutover-channel-record.
IR 30/model ABI 89 unchanged. Parallel file-helper changes remain excluded.
- 96 focused pytest cases passed without skips, including one native
  Portal publication for an entire multiday task, all-partition validation
  before writes, real native cursor failure after a committed range,
  preserved partial/retry/retirement semantics, previous Python cursor
  schema compatibility and warm no-rescan checks.
- Archive range/manifest CTests 2/2; Valgrind range driver zero errors
  and zero live blocks. Isolated Mypy 116 sources clean.
- The previously verified ArchiveRangeReceipt two-task/two-day model
  and its two negative counterexamples remain the same; there is no
  new generated state machine or claim of independent resident acceptance.

No whole-stage gate, remote CI, human-format snapshot or activation.

## 2026-12-07 — Native encrypted archive task ledger

Implementation 97f29e50. The selected resident now binds a native
`ArchiveOutbox` owner and its inventory/sync/retirement contract. The
existing deployment master is provisioned only at its established cold
boundary; native derives and retains the purpose-separated Fernet key.
Empty inspection does not create a key or directory, and an existing
pending inventory with a missing key refuses rather than replacing it.
The actual `.json` envelope, hashed operation filename and plaintext
JSON value format are interoperable with the legacy writer. Under the
native outbox directory fence, inventory authentication is all-or-none;
write uses exclusive 0600 temporary storage, file sync, atomic rename
and directory sync, with explicit failure extent and cleanup. Repeated
stage and existing committed legacy tasks also rejoin synchronization
before publication. Native retirement consumes its exact directory
receipt. The original secret-store 16 MiB default remains unchanged;
the outbox explicitly selects the EVP representability bound instead of
inheriting the smaller secret-document policy. No new crypto protocol,
execution permission, or native lifecycle topology was added.

Exact isolated integration eefaa055 on cee280cb; rebuilt actual native
extension, dependent model host and assembly images, native outbox,
Fernet and secret-file drivers in build/native-cutover-channel-record.
Verified IR SONAME 30/model host 89 dependencies. Parallel file-helper
changes remain excluded.
- 127 focused pytest cases passed without skips: native outbox read/write
  in both directions with the Python envelope, arbitrary historical JSON
  precision, >16 MiB archive fixture with unchanged default secret limit,
  corrupt authenticated inventory, absent key refusal, atomic rename
  refusal, full native-storage/range receipt retry, legacy archive crash
  transactions, native archive/checkpoint/manifest and synthetic secret
  storage interoperability.
- Five selected CTests passed; Valgrind outbox driver zero errors and zero
  live blocks. Isolated mypy 116 sources clean.

Python no longer owns the selected archive ledger's encryption or file
operations. It still handles cold JSON values, batch state coordination,
partition preparation and the existing offloaded archive worker. This is
not the final independent FF archive owner or completion of stage 4.
No whole-stage gate, remote CI, human-format snapshot or activation.

## 2026-12-07 — Native archive task receipt pipeline

Implementation 151b64d5; exact isolated integration a0412f56 on eefaa055.
New batches staged after daily layout adoption carry range_task_version=1.
The selected archive owner exposes a typed Portal complete operation
(ARCHIVE_OUTBOX_ENABLED=2), binding the exact authenticated predecessor
and an ordered range value; a prepared batch, stale predecessor or
changed persisted plan is refused. Admission still belongs to the
checkpoint coordinator. A move-only validated range batch avoids a second
native digest pass. The native owner attaches only its typed plan to the
raw record, preserving opaque historical value spelling. A constexpr
synchronous FF pipeline persists/synchronizes that plan, publishes and
joins all exact range/cursor receipts, then retires the ledger entry,
holding one outbox fence. Failure returns the typed stage, extent and
range evidence without converting an incomplete task into a success.
This pipeline runs on the existing offloaded archive caller, not a new
blocking waiter or an independently scheduled archive lane.

- Rebuilt actual Portal extension and native archive drivers in
  build/native-cutover-channel-record. Exact isolated focused pytest:
  104 passed, no skips; includes existing unmarked range task
  compatibility, native cursor failure with retained opaque data,
  successful restart with zero duplicate append and no Python plan
  persistence/retirement calls.
- Five selected CTests passed. The standalone task driver exercises
  prepared/stale refusal, validation before persistence, changed plan
  refusal and a real second-date cursor failure followed by exact
  two-date recovery. Valgrind reported zero memory errors, zero definite,
  indirect or possible loss, 200 bytes still reachable.
- Isolated mypy: 116 sources clean. Reran the existing ArchiveRangeReceipt
  TLC positive and EarlyRetire/BlindRetry expected counterexamples; all
  passed their declared expectations. The durable task topology is
  unchanged; this is not a new model or a proof of arbitrary I/O guards.

Python still partitions records and coordinates checkpoint admission,
legacy work and offload. No whole-stage gate, remote CI, human-format
snapshot, or activation; independent resident remains unfinished.

## 2026-12-07 — Native authoring of exact daily range proofs

Implementation f54e93f6; exact isolated integration c96a5371 on a0412f56.
The selected normal versioned task now consumes a typed Portal daily
command (ARCHIVE_OUTBOX_ENABLED=3), consisting of canonical opaque row
bytes per date, the authenticated predecessor, timezone and optional
fresh boundary. The old Python prepare/commands/header/digest sequence
is no longer on this path. Native builds the header and authors each
digest once through a move-only validated batch; the same typed range
proof feeds the persisted immutable plan and the external receipt.
Retries parse the native-authored plan and reconstruct the exact
original ranges (including the original recorded-at), reject changed
timezone/body/plan, and do not request fresh boundaries. The existing
FF persist -> publish -> retire pipeline and durable topology are
unchanged. Unmarked pending tasks retain their explicit older codec.

- Actual Portal extension and archive drivers rebuilt in
  build/native-cutover-channel-record; 105 exact isolated focused
  pytest cases passed without skips. Multiday/undated fixture proves
  byte-for-byte portable header/body parity, large opaque integer and
  Unicode preservation, a single encoding per date, real cursor
  failure, and successful retry without Python header/digest/plan
  authoring or boundary probe.
- Five CTests passed. Standalone driver checks fixed header bytes,
  wrong timezone and changed retry body refusal, exact empty-day
  recovery with the original recorded-at. Valgrind of the actual
  native outbox driver: zero errors, zero definite/indirect/possible
  loss, 200 bytes still reachable. Isolated mypy: 116 clean.
- Existing ArchiveRangeReceipt TLC positive and both negative mutants
  passed their expectations, with no new state machine.

The adapter still maps the calendar (ZoneInfo), canonicalizes row JSON,
and validates an externally changed legacy file before a first plan;
checkpoint admission and offload remain Python-owned. No stage-wide
acceptance, remote CI, activation or independent resident claim.

## 2026-12-07 — Native authenticated row-span archive grouping

Implementation 989ed108; exact isolated integration 71973cc0 on c96a5371.
The selected normal archive operation now receives a calendar-only
Portal command (ARCHIVE_OUTBOX_ENABLED=4). It carries the authenticated
predecessor proof, one date per row and ordered date boundaries, not
re-encoded dialogue bytes. Native scans the canonical authenticated
record's array once to capture row spans and typed identity/source
facts, checks cardinality, identity uniqueness within this task and
partition membership, and appends the original span bytes in stable
per-day order. Opaque nested data is neither reserialized nor parsed
into a second JSON DOM. This removes the Python row encoding, grouping
body lists and body-bearing archive commands from the selected
publication path; low-level native receipt fixtures remain available
without separate Portal publication authority. The existing versioned
range plan and FF receipt topology are unchanged.

- Actual Portal extension and drivers rebuilt in
  build/native-cutover-channel-record. 106 exact isolated focused
  pytest cases pass without skips, including interleaved per-day rows,
  opaque nested values, exact portable bytes, explicit existing
  versioned-plan replay and legacy unmarked ledger compatibility.
  The new path forbids Python row encoding on both first write and retry.
- Five selected CTests pass; standalone driver checks date cardinality,
  absent partitions, duplicate identities, wrong incarnation, exact
  arbitrary-precision/escaped rows and empty task retirement.
  Valgrind reports zero errors and zero definite/indirect/possible loss
  (200 bytes still reachable). Isolated mypy 116 sources clean.
- Existing ArchiveRangeReceipt TLC positive and both negative mutants
  passed their declared expectations; no new state topology.

The Python archive coordinator still reads the cold authenticated
inventory as objects, persists prepared-to-committed admission, supplies
ZoneInfo date facts and cold layout validation, and owns the existing
offload. Native row-span publication is not completion of stage 4 or
independent resident. No whole-stage gate, remote CI or activation.

## 2026-12-07 — Native authenticated archive classification and promotion

Implementation 05d4aaf5; exact isolated integration b497c2bc on 71973cc0.
The selected resident archive now uses Portal ledger classification
(ARCHIVE_OUTBOX_ENABLED=5). C++ authenticates the whole inventory,
extracts only typed identity/source/timestamp spans, checks versions,
classifies against the persisted checkpoint facts and puts an unfinished
immutable plan first. Normal publish/covered/overlap entries carry only
detached facts and the SHA-256 authenticated-record receipt, not the
plaintext body. Only explicit legacy publication and late-cancellation
verification carry an old body. The scanner structurally validates
opaque JSON without numeric materialization, including arbitrary-size
integer and historical Python nonfinite-number spelling.

A selected prepared publication now executes native promotion under the
outbox fence. It checks the actual authenticated predecessor digest,
the generated Jacquard Prepared/Authorize/Committed edge and the
checkpoint classification (including no live overlap). It durably
changes only the state field and returns the exact revised digest before
fallible calendar preparation; retry remains committed even after the
original compact summary leaves the working checkpoint. Calendar
publication and covered/cold retirement check that exact digest under
the native directory fence. Existing committed plan handling and
constexpr FF publication receipt pipeline remain unchanged.

- Actual native extension and drivers rebuilt in
  build/native-cutover-channel-record; 108 focused isolated pytest
  cases passed without skips. The selected path forbids Python
  authenticated-body decode, portable planner, state write,
  header/digest and row encoding during normal publication/retry.
  Tests cover explicit cold payload classification, exact state
  replacement, stale retirement, missing checkpoint and overlap
  refusal, and date preparation failure followed by successful
  recovery without the original compact summary. Opaque values include
  a 3011-digit integer and historical nonfinite spelling.
- Five selected CTests passed. Standalone driver includes malformed
  authenticated nested JSON inventory refusal, exact promotion and
  stale predecessor checks. Valgrind zero memory errors and zero
  definite/indirect/possible loss; 200 bytes still reachable.
  Isolated mypy 116 sources clean.
- Added archive_admission.inc generated relation with actual emitter
  conformance, compile-time edge checks, and root TLC inventory.
  ArchiveAdmissionPhase and ArchiveAdmissionSafety positives passed;
  SkipCheckpoint and SkipRevision produced the intended
  NoUnauthorizedPromotion/NoStalePromotion counterexamples. Existing
  ArchiveRangeReceipt positive and both negative cases passed. The
  models abstract application facts and are not proofs of arbitrary
  runtime JSON or I/O conditions.

Remaining archive adapters: stage/reset-target input authoring, key
provisioning, calendar conversion, cold changed-file/layout validation,
checkpoint fact delivery, and existing Python offload. Independent
resident and whole stage 4 remain incomplete. No whole-stage gate,
runtime activation, remote CI, or human review snapshot.

## 2026-12-07 — Native archive staging and reset-target authority

Implementation 11c9eb2c; exact isolated integration 24e58ce7 on b497c2bc.
The selected archive ledger exposes typed stage/reset-target operations
(ARCHIVE_OUTBOX_ENABLED=6). Python passes the initial canonical authored
JSON once, not an owner-authored prepared record. Under the single
native ledger fence, stage rejects caller-supplied publication fields,
authenticates/validates an existing record and compares its canonical
authored fields (ignoring owner-only state/version/plan), or constructs
a new Prepared record from the actual native layout marker. Existing
legacy task mode is not retroactively changed. An identical stage
rejoins the directory receipt without rewriting the ciphertext;
different authored bytes return conflict. Reset target preserves all
opaque data and updates only the authenticated target field. A
prepared reset can acquire a different successor; a committed target
can only be rejoined, never retargeted.

- Actual native extension and archive driver rebuilt in
  build/native-cutover-channel-record; 109 isolated focused pytest
  passed without skips. Tests forbid the old Python read/compare/
  write/sync and layout checks for selected stage and target operations.
  Exact raw preservation, unchanged repeated ciphertext, 3011-digit
  opaque integer, caller authority refusal, malformed marker and
  committed retarget refusal exercised.
- Five selected native CTests passed. Valgrind of actual outbox
  driver: zero errors and zero definite/indirect/possible loss,
  200 bytes still reachable. Mypy 116 sources clean.
- Generated ArchiveAdmissionPhase conformance checked. Extended its
  safety model with an abstract reset target and committed-target
  invariant; actual TLC positive and checkpoint/revision/target-fence
  mutants passed their declared expectations. Existing range receipt
  positive and both mutants passed; inventory clean. No changed
  lifecycle topology or claim that TLC proves disk effects.

The current native archive adapter still authors initial rows from
the frozen archive capture, provisions the runtime master key,
supplies calendar/date conversion, validates cold changed files and
legacy layout, and delivers checkpoint facts and offload. No stage-wide
or independent resident acceptance; no production activation or
remote CI.

## 2026-12-07 — Native calendar boundary and cold daily validation

Implementation a2b44a20; exact isolated integration 7ee0c06d on
24e58ce7. The selected calendar Portal command now carries only
authenticated predecessor digest and one date per row
(ARCHIVE_OUTBOX_ENABLED=7). The native owner derives the unique dates,
checks the actual adopted layout marker and obtains all fresh range
boundaries itself. The matching durable cursor path reads only the
bounded tail and cursor. A cold adoption or externally changed file
validates its observed UTF-8 JSONL revision in input chunks (one
partial line retained), checking header/date and hashable identity
shape without building a historical identity index. The outbox and cold
archive share one structural JSON grammar and do not materialize opaque
arbitrary-precision numbers. The cold scan rejoins the original path
boundary and refuses malformed, incomplete or changed files. A failed
fresh boundary returns its typed stage/index/range refusal with no
persisted plan; already planned retries never obtain a fresh boundary.

- Actual native extension and both archive drivers rebuilt in
  build/native-cutover-channel-record; 110 exact isolated focused
  pytest cases passed without skips. The selected path forbids Python
  layout, probe and historical validation; an externally malformed
  daily file leaves a committed task without a plan, and repair
  permits exact append. A real interrupted publish rejoins its
  original plan even with an invalid old cursor.
- Five native CTests passed. Range driver checks cold multi-chunk
  rows, arbitrary opaque values, invalid header/identity/JSON and
  incomplete-tail refusal, and matching-cursor reuse. Both drivers
  Valgrind zero errors and zero definite/indirect/possible loss;
  range zero blocks in use, outbox 200 bytes still reachable.
  Isolated mypy 116 clean.
- Generated admission relation conformance and all eight existing
  admission/range TLC positive and expected negative cases passed.
  No changed durable topology; file/payload guards remain runtime
  obligations.

Python still performs ZoneInfo calendar conversion, authors the initial
archive rows, provisions the runtime master key, supplies checkpoint
facts and existing offload. Explicit pre-range layout migration remains
a cold compatibility path. No whole-stage gate, independent native
resident acceptance, runtime activation or remote CI.

## 2026-12-07 — Native authenticated archive calendar

Implementation bddb15eb; exact isolated integration 9c2795d1 on
7ee0c06d. Normal calendar publication Portal command now contains only
(operation ID, authenticated predecessor digest)
(ARCHIVE_OUTBOX_ENABLED=8). Classification no longer exports a row
timestamp array. The native owner derives date partitions directly
from authenticated timestamps and timezone, and authors the UTC
recorded-at wall clock. Invalid/naive historical clocks stay undated;
unknown named zones and unrepresentable civil dates refuse explicitly.
Python only consumes the detached exact range receipt; it does not
instantiate a timezone or compute dates for selected calendar tasks.
Explicit old-layout/late-cancellation payloads retain their cold codec.

Timezone rules are provided by CCTZ v2.4 pinned at
981dc6b192121ebbae8431c26069cadbb86b5930. The actual dependency is a
verified private local source export, built into a hidden PIC static
archive with -fno-exceptions, with no automatic download or new
runtime dynamic dependency. The build archive is 220 KiB on this
machine; this is not an end-to-end PSS or latency result. CCTZ reads
system IANA zoneinfo; parity assumes equivalent timezone data to
Python's ZoneInfo. Native wheel/live and independent resident builds
now require PAL_NATIVE_CCTZ_SOURCE_DIR alongside the existing local
dependencies. Upstream license is included and a portable wheel
metadata build confirmed its distribution entry.

- Actual Portal extension and three archive drivers rebuilt in
  build/native-cutover-channel-record; 122 focused isolated pytest
  passed without skips. Independent calendar differential checks
  6,424 input/zone combinations, including eight timezones, 1850–2099
  historical/future TZif rules, midnight fractions, explicit offset
  seconds, basic and week dates, permissive legacy separators,
  malformed/naive timestamps and overflow/invalid zone refusal.
  Selected archive fixture forbids Python ZoneInfo and record_path
  even when a task's authenticated timezone differs from the writer.
- Six native CTests passed. All three archive drivers Valgrind zero
  errors and zero definite/indirect/possible loss. Range driver zero
  live blocks; calendar 51,800 reachable bytes in 17 blocks and outbox
  1,312 reachable bytes in 10 blocks, including CCTZ's process
  cache; no whole-process leak-freedom claim. Isolated mypy 116 clean.
- Generated admission relation conformance and eight existing
  admission/range TLC positive and expected negative cases passed.
  No changed durable state topology. The calendar grammar/zone data
  remain runtime payload obligations checked by differential fixtures.

Remaining archive work: runtime master-key provisioning, initial
archive capture/redaction and existing checkpoint/offload owner,
explicit legacy layout/late-cancellation import. New CCTZ dependency
checked on the current Linux x86_64 build; macOS/AArch64 not claimed.
Independent resident and whole stage acceptance remain incomplete.
No remote CI, production activation or human release snapshot.

## 2026-12-07 — Native resident deployment master-key owner

Implementation 9a567a63; exact isolated integration abf4cbaa on
9c2795d1. The selected mapped journal (blocking/FF async) and archive
outbox now construct their native key owners from the runtime root
and admission mode only (PERSISTENCE_NATIVE_MASTER_KEY_ENABLED=1,
ARCHIVE_OUTBOX_ENABLED=9). No master-key bytes cross Portal. Native
resolves the existing deployment key into a move-only Key and derives
the existing purpose-separated native keys. The 32-byte random
URL-safe Base64 disk format and native/Python encrypted journal and
Fernet archive formats are unchanged. Empty read-only inspection is
explicit and creates neither directory nor key; the existing
read-only journal sentinel cannot be used to write.

Native creation checks both resident mapped/legacy state and encrypted
archive inventory before admitting a missing key. It uses descriptor
root/directory creation, exclusive 0600 temporary, file sync, atomic
no-replace hard link and final directory synchronization, with cleanup
and failure extent preserved. A concurrent existing key is rejoined,
not replaced. Present malformed or indirect key files refuse. The
native resolver is scoped to resident persistence; it does not inspect
or migrate sidecar-owned checkpoint databases or change their separate
APIs. No broader all-purpose deployment inventory guarantee is claimed.

- Actual Portal extension and selected storage drivers rebuilt in
  build/native-cutover-channel-record; 154 exact isolated focused
  pytest passed without skips, including mapped-journal full focused
  suite, blocking/FF async constructor, native/portable interoperability,
  native/portable key creation race, missing key refusal across both
  resident storage domains, malformed/symlink refusal, profile marker,
  and archive regressions. Isolated mypy: 116 sources clean.
- Eight selected CTests passed. Standalone native key driver exercises
  two forked creators and exact winning proof, empty read-only root,
  existing legacy Base64 key, permissions and durable evidence refusal.
  Memcheck key driver parent zero live blocks; two fork children
  zero definite/indirect/possible loss and zero errors, with inherited
  reachable process allocations on _exit (323,563 bytes each).
  Archive driver zero errors and zero definite/indirect/possible loss
  (1,312 reachable bytes).
- Added root TLC inventory RuntimeKeyPublication positive and expected
  Replace/IgnoreEvidence/EarlyReceipt negative cases, all actually
  passed. The model checks the guarded durable publication transaction
  and concurrent winner; no new resident lifecycle state is introduced.

The archive capture/redaction and checkpoint/offload orchestration
remain outstanding, as do the explicit legacy compatibility paths
and independent resident composition. No stage-wide gate, remote CI,
production activation or human review snapshot.

## 2026-12-07 — Archive preview already projected at the native owner

Implementation `434edf6a`; rebuilt isolated source `7c7f5bf3`.
Frozen-archive reads and complete checkpoint archive captures now mask
both legacy and current snapshot delivery hints inside the native
projection, against the existing typed snapshot facts. Only the preview
text and `preview_only` flag are exported in the archive row; the
previous `_preview_refs` serialization and Python snapshot-reference
construction are unnecessary. The separate recovery reference contract
is unchanged. No mutation of history, new state machine or disk schema
change is introduced. Credential masking and the remaining initial
archive-record finalization still occur at the existing Python archive
boundary; the portable projection remains the oracle.

Actual extension rebuilt; 57 focused tests passed across frozen archive,
native archive checkpoint, daily conversation history and archive
transactions. The fixture checks both delivery formats, repeated hints,
raw detached rows before finalization, and portable parity with the
Python preview masker forbidden on the native read path. No production
activation or full resident acceptance was attempted.

## 2026-12-07 — Native searchable archive redaction and first-occurrence projection

Implementation `96e9de9c`, isolated source `f03aaf83`. The native
History Owner now finalizes the visible detached rows for both frozen
archive and complete checkpoint capture. It selects first-occurrence
identities before constructing their bodies (not historical archive
dedup), applies snapshot-hint masking and the ordered recognizable-
credential policy, authors `redacted`, and stably orders canonical
nonempty timestamp strings. Native index-only reconciliation still
does not construct or redact a body. The Python archive boundary no
longer runs credential/snapshot masking or deduplicates native rows;
its explicit legacy non-string timestamp comparison remains. The
separate exact encrypted recovery data is not modified. Both receipt
versions are strictly bound (frozen archive 2, checkpoint archive 7);
old unmasked receipts refuse at startup.

The new passive text library uses system PCRE2-8, with the regex classes
generated from the selected build interpreter's exact Unicode
whitespace/alphanumeric/decimal predicates. This avoids a mismatch
between e.g. Python Unicode 15.1 and host PCRE2 Unicode 16.0. Quote
bodies use equivalent possessive repetition, avoiding a frame per
escaped character. The exception-disabled library returns typed
pattern/text/limit errors; a masking failure emits no archive rows
or source bytes in its diagnostic. A nested isolated UTF-16 surrogate
that cannot be safely represented as UTF-8 is an explicit refusal.
The same capture retains its recovery payload. This is recognizable-
credential masking, not a general guarantee that arbitrary text is
free of private information. No new lifecycle relation or disk format.

- Actual Portal extension and native redaction, turn-table, left-IR
  drivers rebuilt in build/native-cutover-channel-record. System
  PCRE2 10.46; new library is linked into selected native payload
  extension. Standalone differential corpus 3,231 synthetic examples
  covers ordered credential patterns, Unicode 15/16 boundaries,
  escaped and recursively encoded diagnostics, malformed quotes,
  two 100,000-escape strings, and explicit invalid nested scalar
  refusal. Actual portable oracle parity passed.
- 262 focused pytest passed without skips, including corpus, archive
  checkpoint, frozen archive/span, turn table, daily history,
  transaction, mapped-journal and service-log regressions. The frozen
  fixture forbids Python masking and checks detached row content;
  ordering and first duplicate are checked before Python finalization.
  Isolated mypy: 116 sources clean.
- Eight selected native CTests passed. Memcheck on exception-disabled
  native redaction driver (ordinary, header, nested redaction, typed
  refusal self-test) zero live blocks and zero errors, 250 allocs and
  250 frees. This is not whole-resident Memcheck.
- Source distribution built with the available system setuptools;
  verified it contains the C++ masker, header and build-time Unicode
  generator. Minimal non-payload live and shapes-only profiles
  configured without PCRE2 targets/dependency. Native wheel not
  rebuilt here; PCRE2 development inputs and overrides documented.

Remaining native persistence work includes the archive capture-to-
staging bridge/DTO and checkpoint/offload orchestration, historical
non-string timestamp comparison and explicitly marked legacy paths.
Independent resident composition is still outstanding. No full stage
acceptance, remote CI, production activation or review snapshot.

## 2026-12-07 — Native compact archive reference and opaque staged batch

Implementation `5087d2a3`, isolated build source `1f55c4c9`.
The selected compact archive path consumes the exact frozen L pin once.
Native History projects/masks the rows; the exception-disabled archive
reference compiler binds the source stamp, incarnation, operation and
timezone, assigns each row to one day, folds per-day/global min/max
instant and first/last ID in one pass, and authors the existing
canonical sorted batch. Only the small lookup header and an opaque
native preparation capsule cross Portal. The portable reference
and native reference are distinct value types: the native type has no
Python body list or portable stage callback. The native capsule owns
the detached immutable authored bytes. The existing stage boundary
copies those bytes into an owning native command before releasing the
GIL; failed/uncertain stage does not consume the capsule. The native
outbox still owns encryption, Prepared, layout version and durable
synchronization/receipt, and obtains the envelope timestamp natively.

New strict capability `HISTORY_ARCHIVE_REFERENCE_ENABLED=1`;
`ARCHIVE_OUTBOX_ENABLED=10`. No disk schema or new lifecycle machine.
Canonical authored bytes rejoin the portable codec, including
finite-number spelling in legacy annotations. A specifically
classified historical non-string timestamp comparison still uses the
explicit portable comparison path; normal preparation errors surface
instead of entering it. Actual publish still derives dates from the
authenticated ledger rather than trusting the preview header. The
read-only reference preparation neither writes files nor provisions a
key, and does not acquire or change the frozen proof.

- Actual extension, archive-outbox and calendar drivers rebuilt.
  128 focused pytest passed without skips; one additional strict
  binding regression passed (129 distinct cases). The native reference
  test goes through the actual resident façade, forbids Python row/date
  processing and portable staging, checks exact header/encoded batch
  parity, survives history reset, injects a not-applied stage failure,
  retries the same capsule and rejoins without rewriting ciphertext.
  Both unmarked and calendar layouts tested; calendar publication
  restores exact per-day rows and retires the complete task.
- Existing 6,424 ISO/ZoneInfo differential examples now compare UTC
  microseconds as well as date, in eight zones and malformed/legacy
  grammar cases; all passed. Isolated mypy: 116 sources clean.
- Six selected CTests passed; native outbox driver includes preparation,
  exact stage rejoin and typed refusals. Valgrind zero errors and zero
  definite/indirect/possible loss; 52,056 reachable bytes (20 blocks,
  process-lifetime library caches). No full-resident claim.

Remaining archive work: reset capture-to-stage still materializes a
Python body; historical timestamp comparison and small reference
rendering/DTO remain. The checkpoint coordinator/offload and independent
resident composition are still outstanding. No deployment, remote CI,
stage-wide acceptance or review-branch snapshot.

## 2026-12-07 — Native reset archive preparation in the recovery capture

Implementation `2d7618d7`, isolated build source `a72e6a0f`.
The selected resident reset now requests a typed native preparation
with the operation, old incarnation and timezone. The native TurnTable
captures complete recovery bytes and the full visible archive in the
same owner call, masks the rows and authors the canonical reset batch
without instantiating a per-day calendar preview. Normal reset returns
an opaque prepared capsule, not a Python searchable row list. It also
reuses the complete capture's detached result-snapshot reference facts
to protect the pre-reset recovery source, instead of re-reading every
Python message for references. Complete diagnostic archive rows and
reset share a native projection function; index-only reconciliation
retains its existing revision caches and never constructs bodies.

The existing reset coordinator stages the capsule at its existing
durable receipt boundary before clearing history, then assigns the
successor and reconciles the saved checkpoint. No disk schema or new
lifecycle machine. Preparation failure retains the exact independent
recovery capture and no partial archive bytes. Only the explicitly
classified legacy non-string timestamp comparison retains a row
receipt and portable ordering. `HISTORY_RESET_ARCHIVE_ENABLED=1`
is strictly required; other native archive receipt versions and
outbox ABI 10 remain unchanged. Complete portable rollback snapshot
materialization and Python checkpoint/reset orchestration are not
removed by this cut.

- Actual native extension, outbox, turn-table and model-left drivers
  rebuilt. 347 focused pytest passed without skips across reset,
  archive/turn table, mapped journal, resident history, runtime state,
  checkpoint metadata and manifest suites. Isolated mypy 116 sources
  clean. Native reset fixture forbids the old archive row path and
  re-reading complete recovery references, checks identical canonical
  staged rows and retained snapshot authority, injects a stage failure
  before reset and verifies unchanged history, then joins the actual
  durable stage, new incarnation, daily rows and task retirement.
- Eight native CTests passed. Native outbox driver covers direct
  reset preparation, durable stage rejoin and explicit legacy branch.
  Valgrind zero errors and zero definite/indirect/possible loss
  (52,056 reachable bytes of process-lifetime library caches).
- No new formal transition authority; the existing tested archive
  and journal relations remain applicable. No full-resident acceptance,
  push, activation, or human review branch derivation.

Remaining persistence ownership: native reset rollback/recovery
snapshot transaction and checkpoint/offload orchestration, historical
timestamp comparison and small reference rendering. Production
independent resident composition remains incomplete.

## 2026-12-07 — Native reset recovery capsule and cold-only rollback read

Implementation `80792a9e`, isolated build source `6323f68f`.
The ordinary native reset now returns two independent opaque owned
values: the authored archive preparation and the complete recovery
checkpoint. The latter is a uniquely owned immutable native capsule,
not Python bytes, turn rows or a reference to a live table. Its small
result-snapshot reference receipt is returned once and reused for
pre-reset protection and unresolved journal receipts. The captured
recovery bytes and cursor remain native across the normal reset and
stage refusal. The C++ table still encodes its complete recovery point
at capture time; this cut eliminates the cross-runtime transfer and
eager Python unpack, not that native encoding.

On a definite failed save after reset, the existing rollback converter
explicitly reads the capsule and materializes the old portable recovery
DTO. It checks the complete capture extent and source incarnation and
does not mutate the shell. Uncertain receipt with unavailable read
instead retains both possible reference sets and leaves recovery
degraded; it does not speculatively unpack or roll back. The old
portable restore/normalization remains an explicit cold migration
debt. New strict `HISTORY_RESET_ARCHIVE_ENABLED=2` rejects the former
eager-byte receipt; archive outbox ABI remains 10. No new lifecycle
state machine or disk format.

- Actual extension, turn-table and model-left drivers rebuilt. 313
  focused pytest passed without skips, including success and stage
  refusal forbidding a native recovery read, definite failed-save
  rollback, uncertain receipt/reference retention, source-incarnation
  mismatch, old receipt rejection and detached capsule reuse after
  the original table is destroyed. The existing Python table
  adapter has a bound-method self-cycle; GC collects it independently
  of the capsule. Cold reads from another thread return the same
  immutable complete capture. Isolated mypy: 116 sources clean.
- Eight selected CTests passed; standalone turn-table Memcheck zero
  errors and definite/indirect/possible loss, 200 reachable bytes.
- Additional actual extension/capsule Memcheck (CPython 3.13,
  PYTHONMALLOC=malloc, no added suppressions): the initial unmatched
  import-only/exercise scripts reported 171,704 vs 172,282 definitely
  lost bytes. Matched identical scripts with 0 vs 100 capsule
  creation/read/destruction iterations both reported exactly 172,282
  definitely lost bytes in 3,137 blocks, zero indirect loss, 432
  possible bytes, and 949 error contexts. Reachable 172,557 vs 172,757
  bytes; Valgrind's existing default suppression counts also differ.
  No incremental definite loss or errors detected in the matched
  capsule exercise; no claim that the CPython process is leak-free.

Remaining: native recovery import/rollback normalization, deferred
native capture encoding if appropriate, checkpoint/offload ownership,
historical timestamp comparison and independent resident composition.
No full-resident acceptance, remote CI, push or activation.

## 2026-12-07 — Deferred native reset recovery encoding

Implementation `6e006937`, isolated build source `d6a65018`.
The native reset recovery capsule now owns detached turn headers and
the already immutable native message-series pins, rather than an
eagerly packed complete recovery buffer. Preparation validates each
visible native record with the existing checkpoint encoder, and
measures its exact MessagePack size using the actual library writer
against a bounded counting sink. Each temporary row is discarded
immediately; the exact full envelope and array header are counted
before reset. The existing 256 MiB recovery and reference limits are
unchanged. The archive projection consumes these same pinned series,
including a captured active draft, rather than reading the live
table twice. No new live mutability, owner access or disk format.

Only explicit cold rollback encodes the recovery proof. It reserves
the exact validated extent, emits the shared envelope, and appends
the canonical records using the library writer, with no complete
intermediate checkpoint DOM. It checks count, measured size and
header boundaries; a mismatched extent refuses. Byte-for-byte
equality with the existing complete checkpoint is tested, including
after history removal and active draft replacement. The existing
portable recovery normalization remains the cold adapter.
`HISTORY_RESET_ARCHIVE_ENABLED=3` requires the typed-record proof;
the internal capsule type is versioned. No new lifecycle machine.

- Actual Portal extension, exception-disabled turn-table and model-left
  drivers rebuilt. 314 focused pytest passed without skips; isolated
  mypy: 116 sources clean. Eight selected native CTests passed.
  Standalone driver exercises count limit/refusal, MessagePack
  array boundaries 15/16 and 65535/65536, complete checkpoint byte
  equality for 0/1/15/16/257 turns, active draft immutability and
  invalid cold-proof extent refusal. Memcheck zero errors and zero
  definite/indirect/possible loss, 4,424 reachable bytes.
- Actual CPython extension/capsule Memcheck with the same raw synthetic
  nonempty record and matched scripts, 1 vs 100 complete iterations:
  both report 172,520 definite bytes (3,142 blocks), zero indirect,
  432 possible, 172,757 reachable, and 952 error contexts with no
  added suppressions. No incremental definite/indirect loss or
  error growth in this exercise; CPython process is not leak-free.
- Matched local benchmark, five alternating fresh processes per ABI,
  96 turns with 256 KiB of non-archive context each (24 MiB) and a
  small visible message. Same build profile and synthetic input.
  ABI 2 vs final ABI 3 medians: 19.22 vs 4.40 ms capture;
  additional current RSS 49.21 vs 1.18 MiB; additional VmHWM
  56.46 vs 1.18 MiB. Reproduction script
  `experiments/native_core/history/benchmark_reset_recovery.py`;
  raw samples at build/native-cutover-channel-record/
  reset-recovery-deferred-final-benchmark.jsonl. This is only reset
  capture, not an end-to-end resident/model throughput claim.
  Temporary old extension copy removed.

Native recovery import/rollback normalization, general checkpoint
coordinator/offload ownership and independent resident composition
remain. No full stage acceptance, remote CI, push or production
activation.

## 2026-12-07 — Native checkpoint payload ownership across journal admission

Implementation `fa706b4d`, isolated build source `57ef5d42`.
An ordinary native history capture now transfers the packed native
value into an opaque immutable Portal capsule. The Python receipt
holds that capsule and small cursor/reference facts, not a Python
copy of the MessagePack payload. Both blocking and asynchronous
journal admission convert the pin to an owning native command value,
then move it into the existing storage lane. There is one native
payload copy at admission so the original remains valid for retry;
this is not a zero-copy claim. Explicit cold portable reads continue
to produce bytes, and explicit legacy packed values retain validation.
The durable encoding, cursor acknowledgement, failure semantics and
record bounds are unchanged. Native profile and history-delta journal
binding require `HISTORY_CHECKPOINT_PIN_ENABLED=1`. No new state machine.

Rebuilt the actual extension and the exception-disabled resident
journal driver (including its typed metadata codec dependency).
307 focused pytest passed without skips; eight selected native CTests
passed; mypy checked 116 sources cleanly. Tests forbid cold payload
reads on ordinary and archive saves, in both blocking and async
modes, and verify that a pin survives replacement and destruction of
its history owner. Standalone journal Memcheck: zero errors, zero
definite/indirect/possible loss, 200 reachable bytes. No full stage
acceptance, remote CI, push or production activation.

## 2026-12-07 — Bounded checkpoint row streaming and typed cursor envelope

Implementation `71ffe285`, isolated build source `e50dcdd4`.
History checkpoint capture no longer builds a JSON array of all changed
turn bodies. The owner derives the changed count and selection from the
same indexed token facts, writes the exact fixed cursor envelope directly
into a bounded native buffer, and uses the established IR/MessagePack
library encoder on one changed row at a time. Unchanged bodies are not
read. The sink refuses a write before its requested capacity would exceed
the 256 MiB transfer bound; no partial receipt is published on failure.
Reference cache ownership, complete/delta cursor semantics and bytes
remain identical. Reset recovery's explicit cold reader uses the same
bounded writer. Its independent counting proof is unchanged.

The exception-disabled standalone driver compares complete, same,
changed, appended, removed, foreign-table and active-draft captures to
the prior whole-DOM encoder, byte for byte. It also exercises exact bound
and one-byte-short rejection, array lengths 0/1/15/16/65535/65536,
MessagePack string and unsigned integer size classes, UTF-8, NUL and
maximum 64-bit tokens. No new state machine or on-disk schema.

Actual extension and driver rebuilt; 307 focused pytest passed without
skips; eight native CTests passed. Standalone turn-table Memcheck:
zero errors and zero definite/indirect/possible loss, 4,424 reachable
bytes. No full stage acceptance, production activation or remote CI.

Matched local benchmark, five alternating fresh processes per version
and case, 96 turns of 256 KiB text each (24 MiB). Old vs final new
capture, measuring before explicit diagnostic byte materialization:

| Case | Old median ms | New median ms | Old / new payload bytes |
| --- | ---: | ---: | ---: |
| Complete | 17.9325 | 9.8061 | 25,186,769 / 25,186,769 |
| One changed turn | 0.1993 | 0.1383 | 264,299 / 264,299 |
| No changed turn | 0.1199 | 0.0518 | 1,947 / 1,947 |

Full capture median additional current RSS 49.38 -> 25.34 MiB,
additional VmHWM 57.09 -> 32.82 MiB. The earlier row-stream-only
version regressed warm capture slightly; the fixed typed envelope
removed that regression. Reproduction
`experiments/native_core/history/benchmark_checkpoint_capture.py`,
raw data `build/native-cutover-channel-record/checkpoint-stream-typed-benchmark.jsonl`.
Old binary copy removed. These are synthetic native capture measurements,
not end-to-end resident or model throughput claims.

General checkpoint coordinator and cold restore ownership still remain.

## 2026-12-07 — Native resident recovery snapshot view

Implementation `be4107ee`, isolated build source `656d1c1d`.
The journal now distinguishes ordinary authenticated durable read from
explicit resident recovery read. The existing FF storage owner restores
the detached indexed snapshot and marks saved active turns interrupted
with the established restart reason while reconstructing their records.
The indexed durable authority, cursor, message values, references and
other module payloads are not changed; no new disk write occurs until
the existing restore/rebase transaction. The same typed view is
available through blocking and async Portal commands, with capability
`PERSISTENCE_RECOVERY_VIEW_ENABLED=1`. No new state machine.

Resident startup consumes the recovered view directly rather than
deep-copying the entire Python snapshot to mark the turn state. On
native manifest schema upgrade, only the admitted outer header/module
map changes; no payload deepcopy is needed. The legacy oracle remains
in the persistence adapter. The broader portable message normalization
and candidate installation still remain at the cold restore boundary.

Actual extension and exception-disabled storage driver rebuilt.
184 focused pytest passed without skips, including native recovery
vs portable byte-value parity on malformed/missing legacy metadata,
both journal modes, empty recovery, unchanged durable head, subsequent
unchanged save, and an isolated resident application fixture that
forbids portable transformation/deepcopy on native journal recovery
for both current and readable older module schemas. The fixture is
not the independent native resident executable gate. Eight selected
CTest passed; mypy checked 116 sources. Native standalone journal
Memcheck: zero errors, zero definite/indirect/possible loss, 200
reachable bytes.

An additional architecture check returned 187 passed and one failure:
existing runtime import cycle `execution.file_edit` ->
`execution.native_file_text` -> `execution.file_edit`. The identical
failure was independently reproduced from pre-change isolated HEAD
`e50dcdd4` using the committed test and source archive; this change
does not modify those modules. The all-repository architecture gate
is not green. No full cutover acceptance, push or activation.

## 2026-12-07 — Native checkpoint shell composition

Implementation `94b7c19b`, isolated build source `76315761`.
The selected native history checkpoint coordinator now contributes
one typed identity and a list of detached module-owned payload DTOs.
It does not author a complete Python snapshot map or pack it as one
MessagePack value. The FF journal lane consumes that typed shell along
with the native L1 capture and typed memory metadata. C++ authors the
established snapshot schema, rejects duplicate/invalid module records
and invalid identity, enforces the aggregate size/node/depth contract,
and joins the same delta/commit procedure. Per-module Python payloads
remain explicit extension contributions; opaque values and exact
durable schema are unchanged. Native archive reconciliation can read
the selected memory contribution without building the outer dictionary.

`PERSISTENCE_TYPED_SHELL_ENABLED=1` is required for the native
history-delta binding. The selected coordinator rejects a non-typed
shell, rather than falling back. The explicit low-level packed-shell
fixture interface and the portable snapshot/reset DTO adapter remain;
no new lifecycle machine or disk format.

Actual Portal extension and exception-disabled journal driver rebuilt.
328 focused pytest passed without skips, including blocking/async
typed shell persistence, opaque nested data and 64-bit values,
duplicate module/invalid schema/invalid payload/foreign identity
refusals with unchanged authenticated head, recovery and archive
reconciliation. Native checkpoint/metadata tests forbid full Python
snapshot assembly, identity-dictionary export and full-shell packing.
The standalone driver verifies old-value parity and rejects a scoped
payload whose depth would exceed the aggregate envelope bound. Eight
selected CTests passed; mypy checked 116 sources. Journal Memcheck:
zero errors and zero definite/indirect/possible loss, 200 reachable
bytes. Existing all-repository import-cycle gate remains unresolved.
No full cutover acceptance, push or production activation.

The remaining restore normalization, complete resident checkpoint
lifecycle orchestration and native executable composition are not
claimed complete.

## 2026-12-07 — Complete native Identity domain owner

Implementation `d944b7fc`, isolated source `67a58814`.
Production native composition now binds one `ResidentIdentity` Portal
facade. The C++ owner contains the durable SQLite repository and published
projection together under a leased FF lane. Defaults, timezone update,
coherent refresh, profile read and pinned/candidate prompt selection are
native business operations. Python no longer reads durable rows, renders
preference values and publishes a second native object to coordinate
these operations. Only public DTO conversion and registration remain at
the Python edge. Invalid profile conversion leaves the old projection
intact; a post-commit conversion failure retains its committed extent.

The independent `pal_native_identity_owner` library is compiled with
`-fno-exceptions`, `JSON_NOEXCEPTION`; its cold codec preserves opaque
JSON number lexemes (including integers larger than machine range),
ordered nested values, Python-compatible display of valid values and
Unicode printability using a build-time table. Invalid profile shapes
receive a typed refusal rather than silently replacing the stored
preferences. The existing SQLite schema and prompt freeze/compact
contract are unchanged. No new state machine.

Module acceptance: 58 focused pytest passed plus five selected identity
architecture cases (63 total), including independent legacy prompt/DB
parity, 200 generated binary64 values, wide integers, Unicode/escaping,
refresh/pinned behavior, corruption/refusal, explicit committed extent,
and guards against the old Python ORM and projection publication.
Two native CTests pass; the standalone FF repository/service driver has
no libpython dependency; Memcheck zero errors and zero
definite/indirect/possible loss, 200 reachable bytes. Mypy 117 sources
clean. Native bootstrap now selects this facade directly; no independent
whole-resident startup or full cutover acceptance claimed. No deployment.

Per revised user priority, optional narrow-profile receipt optimization
is deferred in the identity README; no performance tuning or benchmark
was part of this module acceptance.

## 2026-12-07 — Native resident checkpoint transaction coordinator

Implementation `fdaee268`, isolated source `e5c3f758`.
Selected NativeManifest composition now binds an explicit
`ResidentSnapshotTransaction` Portal owner
(`RESIDENT_SNAPSHOT_TRANSACTION_ENABLED=1`). Capture, restore
prepare/install/finish and reverse reset scheduling no longer have a
parallel Python phase authority on the native path. The native owner
issues one exact module/action/index/ticket, joins the matching receipt,
and decides advancement and reset failure continuation. All candidates
must prepare before the first install, and all installs must finish
before deferred links run. A callback's error or cancellation does not
silently confirm anything. The driver is resident-thread-affine; existing
FF Journal effects remain on the storage lane. Python holds and awaits
the module callbacks/candidate DTOs only, preserving the existing
extension ABI. Already-applied installation failure is not claimed to
roll back automatically.

Generated Jacquard `snapshot_transaction.inc` topology and
`ResidentSnapshotTransactionSafety` bounded model both passed actual
TLC with the pinned jar; generated relation conformance passed.
The safety model explores 150 distinct states for 0..3 modules,
with exact-ticket and all-prepared-before-install barriers. Wrong
receipt and early installation mutants both fail their declared
invariant as expected. Runtime guard tests separately cover exact
module/index/receipt, foreign owner, duplicate receipts, empty
transactions, reset failure aggregation and cancellation.

182 focused pytest passed; four selected native CTests, mypy 117
sources. Standalone exception-disabled transaction driver Valgrind:
zero errors and zero live blocks. No performance benchmark or
optimization added. No independent whole-resident acceptance,
activation or remote CI. The remaining module-specific cold history
normalization and independent resident composition are not complete.

## 2026-12-07 — Native startup configuration owner

Implementation `a463e621`, isolated source `deb7a99b`.
Native startup retains one immutable C++ `config::Owner` through the
`RuntimeConfiguration` Portal facade. The owner holds the exact load
receipt and all 33 startup values. Python composition obtains one detached
frozen `RuntimeConfig` DTO; it no longer owns a mutable configuration
revision or reparses the TOML document in native mode. Existing defaults,
field diagnostics, and missing/malformed-file policy are preserved.
Older native binaries without the owner contract fail explicitly.
Cold startup releases the GIL while loading; no new state machine or
asynchronous lane is necessary for this synchronous immutable value.

Module acceptance: 61 focused pytest, one native configuration CTest,
mypy 117 sources; standalone driver Memcheck zero errors and zero live
blocks. Tests demonstrate detached-copy isolation, stable startup
revision after disk modification, new-owner reload, and strict native
owner selection. No local performance tuning, deployment, or full
resident acceptance.

## 2026-12-07 — Cross-module acceptance and remaining ownership gates

Audit of development commit `801b53a7`; actual isolated implementation
`deb7a99b`, clean detached worktree. Combined storage/configuration
acceptance after the configuration-owner change: **191 pytest passed,
6 native CTests passed**, no skips. The pytest selection covers startup
configuration, identity projection/repository, manifest, checkpoint
metadata, archive calendar/checkpoint/range/plan/outbox/frozen archive,
and resident checkpoint. The native selection covers archive redaction,
identity projection/repository, configuration, manifest and snapshot
transaction. These are module-level results, not an independent legacy
comparison or a whole-resident gate.

The following required gates remain open in current source:

| Plan gate | Current evidence |
| --- | --- |
| 0 / 6: independent resident bootstrap | CMake declares the static `pal_native_resident_owner`, demo executable, and CPython extension. `src/pal/main.py` still selects the resident through `asyncio.run`; `runtime_app.py` calls Python composition. The built extension has unresolved CPython ABI symbols (e.g. `PyModule_Create2`). A shared object without a libpython DT_NEEDED entry is not proof of independence. The native configuration driver does link without libpython. |
| 1 / 4: native history restore | `src/pal/memory/runtime_state.py:337–365` still constructs Python L1TurnIR records from checkpoint payload before preparing the native table. The metadata, root, durable storage and coordinator acceptance do not prove elimination of this conversion. |
| 2: sole model service | `src/pal/bootstrap/service.py:280` creates LLMRuntime; `NativeRouteAdmission` and its selection call sites still exist in the model adapter. |
| 3: sole turn/prompt owner | `src/pal/core/native_host.py:98–112` builds AgentTurnRuntime and NativeRoundEffects; Python AgentTurnRuntime imports TurnExecutor. |
| 4: complete native memory composition | `src/pal/bootstrap/service.py:297` creates MemoryService. Identity, startup configuration and checkpoint coordination are separately accepted modules only. |
| 5: architecture boundary | Actual `tests/test_import_boundaries.py` remains 1 failed, 3 passed. The cycle includes `pal.execution.file_edit → pal.execution.native_file_text → pal.execution.file_edit`, independently reproduced before the recent storage/config changes. |
| 6: shared resident composition | `src/pal/bunshin/runner_components/agent_runtime.py` imports AgentTurnRuntime; `runtime_build.py` still creates LLMRuntime. |

No new optimization or performance claim. No tests in the preceding
selection establish full four-shape, independently running legacy,
real socket dogfood, whole-resident exception-disabled or leak-free
acceptance. No release or activation. The original exit criteria remain
unchanged.

## 2026-12-07 — Native service-log masking boundary

Implementation `bd6b64b8`, isolated source `53af845d`. Native CLI startup
binds the complete four-rule service-log policy in the existing
exception-disabled native redaction library through Portal
(`SERVICE_LOG_REDACTION_ENABLED=1`). The archive projector and the service
log function share those rules rather than maintaining two native
implementations. The Python logging formatter and macOS text-stream
adapter receive one bound value converter; the explicit portable mode
retains its old policy. This does not change log destinations, runtime
permissions, or execution behavior.

The native typed masking refusal, malformed Portal receipt and conversion
failure publish static diagnostic codes, not original log text or exception
content. Failed formatting likewise cannot pass a raw LogRecord to the
standard logging error handler. This does not claim that all existing
diagnostic producers use the same sink, or that all credential syntaxes
are recognized.

Actual extension and exception-disabled driver rebuilt. 75 focused pytest
passed without skips, including the portable service-policy oracle,
384 Unicode/token boundary combinations, actual native formatter and
syslog-adapter binding, malformed receipt/format refusal, archive corpus
and checkpoint/frozen archive regression. macOS sink tested with a detached
adapter fixture, not on macOS. Native redaction CTest 1/1 and Memcheck zero
errors/zero live blocks. Mypy contract suite 117 sources clean; direct
checking of service_logging.py still reports its pre-existing read-only
TextIOBase.encoding property override. No new lifecycle state machine,
performance optimization, remote CI, or activation. The independent
resident/old business-owner gates in the preceding audit remain open.

## 2026-12-07 — Recorded streams through each actual shape SO

Test implementation `c9c8460a`, isolated source `3f3888e8`.
The preceding corpus assertions exercised decoder source compiled into
the validation driver, whereas each dynamically loaded image had only
a small non-streaming fixture. The new image corpus gate uses 110 fixed
recorded/documented cases (including both successes and explicit
refusals); the actual four production images run their streaming ABI
with a finite in-memory HTTP fixture. The fixture acknowledges cancellation
of unread fixture events and supplies the physical terminal receipt.
It compares the full serialized terminal outcome, usage, text/reasoning
and inert observation counts with the separately verified decoder, then
joins close and proves quiescence before unloading the image. It never
executes a tool, uses real credentials, or opens a network connection.
No production semantic/transport change.

Actual existing exception-disabled build: 291 SDK/independent corpus
pytest plus 110 image-corpus pytest passed, no skips; all seven
`native-shape` CTests passed including both corpus suites registered
with the explicit pytest interpreter. Memcheck on each of the four
image smoke checks and one completed and one refused recorded stream
per shape: zero errors, zero definite/indirect/possible loss; 5,582 bytes
still reachable per process. These are fixture-process results, not
whole-resident claims. The image driver links the shared native IR
without Python or curl. SO SHA-256 in shape order:

- openai_completion: `0c9a72d2117aa101e24f12a2d1d7795252f13583c735dd250e87621a98a8d845`
- anthropic_messages: `11f83e54fb2c2badae350487230ba07ec1e821269dfa62ce0203f281daf8e185`
- openai_response: `b4a2ca6551067909a464d27470aae542bfd9f14160edfd80520360f014b6c872`
- gemini_interactions: `b7e331568781e85ec6883a93dbf6644d01e27f3e627988ab9f1d88c1f03dde18`

No new lifecycle relation, no performance tuning, no release or activation.
The recorded shape acceptance is stronger; the resident cutover gates
remain open.

## 2026-12-07 — Independent checked shapes-only build

Rebuilt the complete shape-test target from isolated source `3f3888e8`
in a separate directory with `PAL_NATIVE_SHAPES_ONLY=ON`,
`PAL_NATIVE_BUILD_TESTS=ON`, Release and `PAL_NATIVE_LEASE_CHECKING=ON`.
The build graph contains neither resident owner/CPython extension nor
model host/HTTP/demo targets. Verified actual compiler flags contain
`-fno-exceptions`, `JSON_NOEXCEPTION`, `-UNDEBUG`, Lease checks and
C++20. No reused resident image or IR shared library. The clean Portal
source was exported at its pin rather than using the local dirty
Python-binding checkout. Compared the used header source exports with
the corresponding git archives: FF 60, Jacquard 6, Lease 7, Portal 44,
all zero mismatches. Corrected the stale Lease pin in the dependency
README to the CMake pin `f99738a7`.

All seven labeled CTests passed, including 291 SDK/independent oracle
and 110 actual-image recorded cases. Memcheck of each of the four
separately built images: zero errors and zero definite/indirect/possible
loss, 5,582 reachable bytes per process. The driver has no dependency
on Python or curl. The shape-only build's SO SHA-256 values:

- openai_completion: `1ac865b570a4004cdcc0ab8f4edad1b5415de1e34fe3ebc41fdf0da80359199f`
- anthropic_messages: `2053b4f73e5f091c36089487c44e478bbb68d3d5644ab2018ff7b7b0c11f55cb`
- openai_response: `99078ad696a972594be8f3e01465e362b81ec2e38192f2474b871fa740898cb9`
- gemini_interactions: `42a62dac98cff57763236bf6e0723488fc384330ebe0137285862118f2d5e622`

This closes the separately built checked-shape acceptance gap, not the
independent whole-resident or full migration gate. No performance tuning,
provider connection, production activation, or change to execution behavior.

## 2026-12-07 — Native passive memory metadata ledger

Implementation `bde69f68`, isolated source `16a93eb7`.
Native bootstrap now binds a versioned `MemoryMetadataOwner` in the
exception-disabled manifest/persistence library
(`PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED=1`). Its sole resident-affine
value contains the context epoch, compaction receipt records and recorded
handoff identifier set. No Python dict/set remains the authority for these
values in native mode; existing attribute reads/edits cross Portal as
detached value candidates. The owner rejects foreign threads, wrong
version, mismatched/duplicate receipt identities, malformed receipt fields,
and empty identifiers without modifying current state. Multi-entry receipt
updates prepare the whole map before publishing. The legacy composition
binds its own explicit portable metadata store.

Checkpoint capture obtains one coherent detached value. Restore binds a
new private metadata owner during prepare, and install transfers the
prepared owner alongside the existing memory candidate. The durable
schema, history-root authority, authorization and execution logic are
unchanged. The C++ owner is synchronous and contains no cross-thread
borrows or shared mutable state; no new state machine or I/O lane.
The actual private bootstrap test checks the bound native owner and
checkpoint view without starting a turn or executing tools.

96 focused pytest passed without skips; after adding batch-update
refusal, the affected 42 tests were rerun and passed. Three relevant
native CTests and mypy 118 sources pass. Standalone manifest/metadata
driver Memcheck zero errors and zero live blocks. The static import
SCC inventory is exactly unchanged (pre-existing 13-node execution
cycle remains). No performance benchmark; optional narrower metadata
commands are deferred in the memory README. L1 cold record
normalization, independent complete Memory/Resident composition and
the other remaining cutover gates are still open. No activation.

## 2026-12-07 — Native delayed archive coverage proof

Implementation `6785d45d`, isolated source `06fa20c5`.
Native archive reconciliation's exceptional verify-published disposition
now binds `ARCHIVE_MEMBERSHIP_ENABLED=1`. The C++ range library consumes
only date/identity groups, with the existing cold date adapter retaining
legacy timezone interpretation. The actual native JSONL reader validates
the complete rows, joins the requested keys under the shared directory
fence, and compares the opened/named identity before returning a positive
receipt. Earlier complete rows survive an incomplete trailing line; it
never counts a torn line as coverage. Missing coverage, malformed data,
busy/failure and changed-file evidence are distinct and cannot retire
an outbox entry. Existing exact-digest retirement remains unchanged.
Normal calendar publication does not scan identities or deduplicate.

115 focused pytest passed, including current delayed archive retirement,
negative coverage retaining the exact outbox, no Python daily reader,
Unicode/escaping, lines larger than one read chunk, multiple dates,
torn tail, malformed data and writer-fence refusal. Three native archive
CTests passed. The range driver has zero live blocks/errors; outbox
driver has zero errors and zero definite/indirect/possible loss with
52,056 reachable bytes. Mypy contract suite expands to include the
range/outbox facades (120 source files clean). No new lifecycle state
machine, optimization benchmark, remote CI or activation. The broader
archive coordinator and cold history restore owner remain incomplete.

## 2026-12-07 — Shared repository-working guidance and original-plan re-audit

Static developer guidance now uses a common repository-working text for
Pal and the software_engineering Bunshin profiles (architect, reviewer,
coder and verifier). The contribution reads the canonical profile group
from the bound invocation pack; it does not rewrite profile definitions
or previously serialized profiles, increase tool permissions, or change
the fixed tool surface. The existing static operating-guidance fragment
contains it once, with read-only scope and higher-priority permissions
preserved. This is a prompt contribution change, not a native Prompt
Owner handoff.

Focused static prompt and architecture-skeleton tests: 4 passed;
existing software profile contract tests: 3 passed. The private native
prompt overlay (host ABI 123) passed 86 prompt/layout/context regressions
without skips, and contract mypy passed 120 source files. No C++ rebuild,
new state machine or live activation.

Re-audit against the original plan, not the narrower ABI 116 model
domain milestone:

| Stage | Status and outstanding completion gate |
| --- | --- |
| 0 | Partial: fixed independent legacy baseline and a Python-free static resident owner build exist; production native executable and standalone service graph do not. |
| 1 | Partial: request metadata removed from semantic C++ request, typed owner records and strategy controls, frozen projection work and four-shape regressions exist; cold history import still reconstructs Python L1TurnIR and the original owner-boundary gate is not fully closed. |
| 2 | Partial, substantial domain acceptance: native catalogue, logical Generation/Compact, budget and strategy, model/effort transaction and query receipts through ABI 123. Bootstrap still constructs LLMRuntime, and NativeRouteAdmission/_admit remain in the source; no proof of the specified Python-import-free service graph. |
| 3 | Partial: resident lifecycle reducer and native prompt/layout/history primitives exist; native_host.py still builds AgentTurnRuntime and NativeRoundEffects, with PromptCompiler and TurnExecutor dependencies. |
| 4 | Partial: native startup configuration, identity, checkpoint transaction, history and archive operations have module acceptance; bootstrap still constructs MemoryService and cold restore materializes Python L1TurnIR. |
| 5 | Open: existing native registry/control/channel components are not evidence of sole resident ownership. The prior architecture boundary audit has an unresolved import-cycle failure, not a passing aggregate gate. |
| 6 | Open: runner_components/runtime_build.py still constructs LLMRuntime and agent_runtime.py still uses AgentTurnRuntime. main.py still enters asyncio.run and Python runtime_app composes the resident. No independent production composition without Python business owners. |

Module-level protocol corpus, TLC, independent legacy process comparisons,
private operator results and Memcheck evidence are recorded above and in
native_llm_service_cutover.md. They do not establish a complete release
gate, especially whole-process memory acceptance, all CI batches against
one final artifact, or independent startup without Python. The original
exit condition remains open. No release, push or runtime change.

## 2026-12-07 — Cold checkpoint container refusal

The remaining legacy cold history converter formerly coerced a present
false-valued L1 container into an empty list. An invalid checkpoint
could therefore prepare an empty replacement rather than fail closed.
The converter now distinguishes an absent legacy field or a real empty
array from a malformed present value, before building a private history
candidate. This does not change valid historical record semantics or the
native journal format (the indexed native journal already checks the
array type). It does not retire the Python L1 converter.

The new regression reproduced five silently accepted malformed values
and two wrongly classified non-array values on the preceding source.
After the correction, 50 focused passive checkpoint metadata/owner and
history visibility pytest cases passed on the private ABI 123 overlay
(one bootstrap case deliberately deselected); contract mypy passed
120 files. Both portable and actual native-table restore candidates
refuse the malformed container and preserve the prior nonempty history.
No state topology or activation change. Original stages 1 and 4 remain
open.

## 2026-12-07 — Native ordinary cold history record owner

The ordinary detached checkpoint path now binds
`HISTORY_COLD_RECORD_ENABLED=1`. Native History decodes raw serialized
records, applies explicit absent-field legacy defaults, separates
unfinished draft evidence, retains accepted body and owner records, and
normalizes historical unmatched observation records without inventing
outcomes. Existing per-shape replay-repair images handle changed provider
records; no provider connection or operation submission is involved.
Malformed present fields (including nonarrays and negative revisions) and
duplicate identities refuse explicitly rather than receiving permissive
scalar coercion. The narrowly identified old unsigned reasoning-only
interruption artifact is handled in the historical converter, not by
the live model policy.

Native table preparation now directly constructs the complete private
candidate using the existing replace-all transaction. Its receipt contains
conversation identities and the sole compatibility summary message, not
the complete historical body. The Python memory restore adapter no longer
runs `_turn_from_payload`, constructs L1TurnIR or serializes those DTOs
on this ordinary native route. The test fences both old construction
paths and verifies snapshot equality with the portable owner, exact
summary facts and unchanged live state on refusal. The separately
authenticated parked-cursor import contract is unchanged; this change
does not grant continuation or execution authority. The remaining
Python MemoryService composition, Continuity compatibility DTO, parked
cursor path and overall resident graph are still open.

Actual checked exception-disabled driver and private native binding
rebuilt. 113 distinct focused pytest cases passed across the passive
cold-record, memory metadata/owner, history visibility, profile,
restore/preamble/continuity and archive contract selections (one
bootstrap check deliberately deselected). The detached record suite
also passed all 19 cases against independent legacy commit
`278746586f47da59a16db6e36b60e8378a3792bf` in a separate process.
Three CTests passed (turn table, shape repair, new cold record gate).
The turn-table driver initially exposed an older stale annotation
assertion: commit eb3418be had already removed arbitrary future
metadata from model authority; the record-retention and trusted-field
assertion now matches that existing contract. No production metadata
policy was changed to make the test pass.

The unchanged Jacquard publication topology was checked with the
pinned TLC jar and matching emitter: 20 reports passed (5 safety,
15 expected mutants), including generated relation conformance.
Contract mypy passed 120 files. Detached text-record Memcheck: zero
errors/definite/indirect/possible loss, 200 reachable bytes in IR
parser caches. No new state topology, performance optimization,
external tool execution, runtime activation or remote CI.
Original stages 1 and 4 have advanced, but whole-resident exit
conditions remain open.

## 2026-12-07 — Native current-format archive reconciliation owner

The archive ledger now binds `ARCHIVE_OUTBOX_ENABLED=11`. Its new
ordered reconciliation operation consumes the complete acknowledged
checkpoint facts, rejects any invalid authenticated record before
effects, joins the existing ordered plan, and performs exact
retirement, checkpoint-bound promotion and the existing FF calendar
task in one native call. The late current-format case resolves dates
from the authenticated record and uses the existing native membership
reader; missing coverage or invalid data retains the record.
Native refuses an overlap or missing declared range capability and
does not switch language on refusal. The facade only consumes detached
calendar receipts/diagnostics, or explicitly handles the next older
on-disk record before re-entering the native remaining inventory.
Already joined effects are not claimed to roll back if a later
record fails. No new persistent state machine or change to the
durable schema, cryptographic authorization or execution behavior.

Native binding and exception-disabled storage driver rebuilt on the
private overlay. 79 distinct focused pytest cases passed, including
the 77-case archive outbox/range/plan/calendar, portable archive
transaction and cold history suite, plus two new mixed-format
ordering and invalid-inventory tests. The current-only integration
test fences the old Python classify/promote/complete/retire/date
adapter/body conversion methods and proves one native reconciliation
call for a two-task inventory. Previous cursor-failure fixtures
now induce the same real filesystem fault before that call; the
promotion-before-calendar test uses a missing layout receipt rather
than a now-inaccessible mock method. All three native archive CTests
passed, including standalone current reconciliation and positive/
negative late coverage. The unchanged Jacquard admission relation
conforms to its generated TLA+ relation; actual TLC 8/8 cases
(3 positive, 5 expected counterexamples). Contract mypy 120 files.
Valgrind standalone storage driver: zero errors and zero
definite/indirect/possible loss, 52,056 reachable bytes.

The older archive schema converter and synchronous storage offload
still exist; this is the current-format coordinator handoff, not the
full independent Memory/Resident composition. No optimization
benchmark, activation, push, external tool execution or remote CI.

## 2026-12-07 — Current archive reconciliation on the journal FF lane

The actual v2 async resident now requires
`PERSISTENCE_ARCHIVE_LANE_ENABLED=1` when the native outbox is composed.
One typed reconciliation command runs on the existing FF/libuv journal
producer; no additional permanent thread. Lazy archive key/ledger binding
and destruction stay producer-affine. A typed second completion channel
reuses the prior Jacquard slot and exact ticket/wake receipt contract.
Journal and archive admissions mutually exclude outstanding physical
effects; normal close prechecks both. The facade's descriptor join is
shared by both command families and cancellation or failed notification
cannot discard an actual calendar receipt. No new execution or
authorization path. Only explicitly older archive records continue to
cross the old cold worker adapter, with cancellation also joined there.

158 focused pytest cases passed, no skips, including the complete actual
packed history checkpoint-to-archive path with/without typed memory
metadata. Those two new variants fence any Python worker invocation,
portable snapshot reconstruction and synchronous archive reconciliation.
The dedicated lane fixtures verify dual admission/close guards, repeated
cancellation, receipt preservation under an injected transport failure,
empty/read-only cases and explicit legacy-boundary worker use. Existing
archive outbox, mapped journal, archive checkpoint/transaction and
memory metadata regressions pass. Native binding/driver rebuilt and
standalone CTest passed; contract mypy 120 files. Actual generated
relation conformance and TLC 18/18 reports (6 safety, 12 expected
mutants), including the new two-slot composition invariants and
counterexamples for missing exclusion guard and partial close.
Memcheck standalone journal driver: zero errors/definite/indirect/
possible loss, 200 reachable bytes. No performance estimate, live
activation, push or remote CI.

The synchronous archive staging/reset-target adapter, legacy migration
and complete MemoryService/Resident composition remain open. This is
actual removal of the Python worker from the selected current-format
archive reconciliation, not a claim that all persistence or stages 1/4
are complete.

## 2026-12-07 — Archive staging, reset target and inventory join the storage lane

`PERSISTENCE_ARCHIVE_LANE_ENABLED=2` adds the remaining current-format
archive commands to the existing FF storage producer. One archive slot
carries an explicitly tagged reconcile/write/inventory result; both
journal and archive still share single-flight admission, generated slot
topology and paired close. The native ledger/key is producer-owned for
all current-format archive effects. A failed binding is not retained.
Read-only inventory neither creates an archive owner nor authorizes
a mutation; native write admission refuses read-only lanes.

The resident now selects its archive lane at composition. The compact
archive reference supplies an explicit async staging hook with its
immutable native capsule; the memory install waits for the actual
durable stage receipt before advancing the cut. Native reset uses the
same lane for inventory, staging, target association, journal commit and
archive reconciliation. Existing resident writer serialization also
joins a prior checkpoint before compact staging can submit; cancellation
does not lose a durable stage. The sync archive facade is retained for
explicit offline/cold older-format operations and inspection, not an
ordinary current-format failure fallback.

169 distinct focused pytest cases passed (168 storage/frozen archive
cases plus the portable compact failure regression). Actual native
compact failure preserves L/R and the same capsule can be staged
successfully before install. Actual native async reset fixture fences
synchronous stage/target/inventory/reconcile and Python worker calls.
Repeated cancellation of an actual archive stage joins the durable
prepared record without publishing it; exact re-stage is unchanged.
Read-only inventory and stage/target refusal pass. Rebuilt actual native
binding and exception-disabled driver; two CTests passed. The existing
generated slot and composition check ran actual TLC 18/18 reports (6
safety, 12 expected mutants). Contract mypy 120 files and standalone
journal driver Memcheck zero errors/definite/indirect/possible loss,
200 reachable bytes.

This closes the ordinary current-format archive I/O ownership seam,
not the entire Memory/Checkpoint service or original resident cutover.
The explicit older on-disk converter and Python resident writer/
MemoryService composition are still present. No benchmark, activation,
push or remote CI.


## 2026-12-07 — Cold and warm L1 share the native prompt layout receipt

Ordinary admitted native L1 assembly uses one detached placement path for
cold and warm epochs. Cold instruction rows go directly to the existing
native grouping/rendering contract, with the existing alias projection
between those operations; only rendered system/developer text is returned
to the canonical request facade. Neither epoch reconstructs the full
Python PromptIR, normalized user document or recent history. Candidate
payload semantics, artifact resolution, plugin contributions, and the
separate failure prompt remain unchanged. The active input-owner
precondition is checked before instruction projection.

Focused layout/infrastructure/frozen preamble/native history tests:
72 passed, 133 deselected; existing exception-disabled layout CTest
passed; contract mypy 120 files clean. The cold/warm fixture fences full
PromptIR creation, layout decoding, generic message normalization and
history render, and compares actual instruction parts and metadata with
the portable compiler. One pre-existing frozen-preamble expectation
failed identically at HEAD before this change: the case expected a trusted
owner-only annotation to prevent a plain wire pin. Updated that stale
fixture to the documented eb3418be contract, also asserting the original
annotation remains on the owner message. No request-admission or
execution policy changed. No new C++ ABI or state-machine change.
No live activation, push or full-suite claim.


## 2026-12-07 — Detached history restore includes the cut owner

The checkpoint preparation boundary now builds the actual selected cut
owner against the detached restored table and publishes its restored
stamp (or explicitly promotes a candidate with no saved cut) before
any live service mutation. Install no longer constructs a new HistoryRoot
after replacing the live L1 table. It publishes the prepared cut owner,
table and metadata owner together, retaining the existing portable and
native backends, saved cut identity and counter semantics. Facade set/list
copies are also made before publishing. No new native transition or ABI;
the existing RESTORE/PROMOTE owner contract is exercised at preparation.

219 focused pytest cases passed (73 cold/restore/metadata, 2 portable
memory restore and 144 history/authority/archive cases). Injected native
cut owner refusal for both a saved cut and a missing-cut historical
payload leaves live L1, root, metadata, timestamps and captured snapshot
unchanged. Successful publication is fenced against owner construction,
read, prepare and commit while retaining the exact prepared root. Contract
mypy 120 source files clean; the additional explicit import dependency
is acyclic. This closes a post-publication fallibility seam, not the
entire native Memory domain or standalone bootstrap. No full suite,
deployment or remote CI.


## 2026-12-07 — Independent native entry and configuration command

Added the opt-in `pal-native` executable, distinct from the Python-linked
demo and Portal extension. It implements the actual startup configuration
owner's read-only inspection through an explicit runtime root. The build
can select only this entry and its existing typed config owner; it does
not need the Python runtime or provider/plugin graph. Missing config with
defaults, malformed input, unreadable input and field diagnostics have
explicit status; output contains known fields and syntax location, not
authored values. Unsupported commands are refused. Existing native
startup defaults and Python composition are not changed.

Fresh Release bootstrap build and the existing pinned native full-profile
build both passed `native_bootstrap_config_test` and
`native_runtime_config_test`. The private CMake fixture tests clean,
missing, invalid field, syntax error, unreadable input, invalid command,
no file mutation/creation and no authored-value disclosure with unusable
Python paths. The actual entry and config objects compile with
-fno-exceptions; ELF DT_NEEDED lists only libstdc++ and libc, with no
undefined Python symbols. Memcheck on the actual entry with a valid
private TOML reports zero errors and zero live blocks (27 allocations,
27 frees). No live deployment, no release or full-suite claim.

Stage 0 now has a real independent entry target and implemented startup
configuration command. It does not yet compose the whole resident or
implement `run`; stages 0/6 exit gates remain open, and this must not
be reported as the independent full-turn acceptance.


## 2026-12-07 — Native independent checkpoint authentication

The independent entry now joins the actual native cold journal recovery
read. Factored the existing key implementation into one static
`pal_native_runtime_key` library shared by the manifest/Portal build and
the entry. No new key algorithm, data format, recovery parser, or
journal state relation. `check-checkpoint` uses an explicit read-only
owner, authenticates and reconstructs the existing committed v2 record
chain, and reports only absence, sequence or typed refusal. An observed
empty journal does not provision a key or later read under a synthetic
key. Legacy evidence, malformed data and missing key do not become
successful empty observations.

The standalone Release entry now builds against the pinned Jacquard,
existing config loader, nlohmann_json and OpenSSL. Three isolated CTests
pass. The private native writer fixture creates a base and one delta;
the actual independent CLI reads sequence 2 with unusable Python paths.
Tests preserve exact file inventory and hashes, refuse missing keys
without provisioning and corrupt head evidence without replacing it.
ELF dependencies are libcrypto, libstdc++ and libc; no Python symbols.
Actual entry Memcheck: zero errors and zero live blocks (6,722 allocs
and 6,722 frees on the private base/delta fixture). Rebuilt the real
Portal extension in the pinned coexistence build after separating the
key library; five CTests passed, and 99 journal/checkpoint/metadata/
archive-outbox pytest cases passed without skips.

No production startup, restore installation or generation is claimed.
This is independent cold checkpoint admission evidence, not full
semantic module compatibility, runtime graph composition, deployment
or the final plan gate.

## 2026-12-07 — Scoped native memory metadata mutations

`PERSISTENCE_MEMORY_METADATA_OWNER_ENABLED=2` now gives the resident
passive metadata owner seven explicit typed mutation operations: epoch
assignment, receipt replace/merge/erase, and identifier set
replace/union/subtract. Input shape, all receipt identities and fields,
and set values are checked before publication. A rejected batch leaves
all previous metadata unchanged; missing erase has its own outcome.
Whole-value replacement remains only the detached restore preparation
contract. The Python value facade no longer reads or builds the complete
current ledger before ordinary mutations. A successful command returns
status rather than exporting the new ledger. No dispatch, permissions,
history transition, archive effects or persistent schema changes.

Rebuilt the actual Portal extension and exception-disabled native
metadata owner/journal drivers. 88 focused pytest cases and two native
CTests passed, including the native bootstrap binding, foreign owner
refusal, invalid mixed batches, missing erase and fences against
full-ledger read/replacement during mutations. Independently compared
256 deterministic passive metadata operations against the original
Python baseline 27874658 in a separate process; all intermediate
epoch, ordered receipt and identifier values match exactly. Contract
mypy 120 source files clean. Standalone metadata driver Memcheck zero
errors and zero live blocks (26 allocations, 26 frees).
The bootstrap-only build no longer registers tests requiring an absent
manifest library; three independent entry/configuration CTests pass.
No new state machine and no full resident cutover or deployment claim.


## 2026-12-07 — Passive file-edit contract dependency separation

The shared edit-input validator, error spellings and failure DTO
constructor now live in a dependency-neutral contract module. The prior
portable imports remain compatibility aliases. Native file-text adapter
consumes the same definitions directly, eliminating its direct runtime
dependency on the portable file-edit implementation. No change to file
operation behavior, access, authorization, transport, or dispatch.

56 focused contract and local-file regression tests passed, including
malformed input, read-before-edit refusal and post-commit failure extent.
The repository import gate now passes three of four cases; the first
reported cycle is no longer the direct file_edit/native_file_text pair,
but the broader dependency through native_logical_state/native_file_async.
A complete SCC walk using the same AST import rules identifies one
13-module file subsystem SCC: file_edit, file_read, file_registry,
file_write, native_file_async, native_file_commit, native_file_io,
native_file_mutation, native_file_operations, native_file_read,
native_file_registry, native_file_text, native_logical_state. The
original architecture gate remains red; its remaining cycles are not
masked by changing tests or moving runtime imports under TYPE_CHECKING.

The authoritative checkout contract mypy still reports three pre-existing
typing failures in native_logical_state.py and native_file_registry.py.
All three reproduced against a fresh source archive at ba54355a,
independent of this edit. The prior projected overlay's passing mypy
is not sufficient evidence of the current full checkout gate. No
native ABI or state-machine changes, deployment, or whole-resident
acceptance.

## 2026-12-07 — Combined passive-phase acceptance and plan re-audit

Source commit `19a66315`; Python tests ran from the authoritative
development checkout, with `build/native-cutover-channel-record`
actual native artifacts. Compared every tracked C++ source/header/
generated DSL file in history (24), persistence (23), identity (8),
config (1), prompt (4), shape (48), IR (2), and public native include
(68) against the pinned build source overlay: zero differences.
The full build overlay intentionally does not represent all execution
files of the development checkout. It cannot establish a full
authoritative production artifact.

Combined local acceptance:

- 377 focused History, checkpoint, archive, metadata, identity,
  configuration and prompt cases, no skips. Selection:
  `test_frozen_preamble`, `test_history_archive_transactions`,
  `test_history_root_authority`, `test_mapped_resident_journal`,
  `test_native_archive_{calendar,checkpoint,lane,outbox,plan,range}`,
  `test_native_cold_history_restore`,
  `test_native_identity_{projection,repository}`,
  `test_native_memory_{checkpoint_metadata,metadata_owner}`,
  `test_native_runtime_config`, `test_resident_checkpoint`,
  `test_resident_history`, `test_runtime_config`,
  `test_native_prompt_layout`.
- 401 offline SDK/reference/actual-DSO shape corpus pytest:
  `test_native_shape_image_corpus.py`,
  `test_native_independent_shape_protocol.py`,
  `test_native_sdk_protocol.py`. No network or runtime execution.
- Rebuilt selected native drivers from matched sources. 19 CTests
  passed including independent entry, configuration, key, manifest,
  snapshot transaction, archive, identity, history/table/visibility,
  prompt layout and metadata owner.
- Actual TLC and generated-relation checks of
  `check_resident_journal.py`, `check_snapshot_transaction.py`,
  `check_history_cut.py`, `check_compact_run.py`,
  `check_turn_publication.py`, with the pinned Jacquard and approved
  TLC jar. All 53 reports pass (18 safety, 35 expected mutants);
  no inventory-only substitution.
- Unsuppressed Memcheck on metadata owner, resident journal, snapshot
  transaction, turn table and history cut: zero errors and zero
  definite/indirect/possible loss. Journal retains 200 reachable bytes,
  turn table 4,424 reachable bytes; the other three have zero live
  blocks. Whole process startup/generation/shutdown is not covered.

Re-audited original plan exit criteria against actual current source.
Stages 0/6 remain open: `pal-native` has only read-only startup
configuration/checkpoint commands; `main.py` still enters asyncio and
`runtime_app.py` still composes Python. Stage 1 ordinary native cold
history import and trusted semantic projection have substantial
acceptance; the explicit separately authorized parked-cursor path and
full dual-track final gate remain open. Stage 2 still constructs
`LLMRuntime` in bootstrap and retains the legacy route admission
adapter; domain-level native model acceptance is not a whole-owner
cutover. Stage 3 still passes ordinary native resident effects through
`NativeRoundEffects` and Python `AgentTurnRuntime`. Stage 4 ordinary
cold table/cut/metadata candidates, native scoped mutations and archive
lane now pass the combined selection, but `MemoryService` remains a
Python business-level owner and restored module composition is not
independent. Stage 5 still has the documented 13-module import SCC and
three pre-existing contract typing errors in the authoritative checkout.
Stage 6 still constructs Python MemoryService/LLMRuntime in the
Bunshin runtime builder. No full resident acceptance, performance
claim, release, push or activation. Next ownership work must address
the actual service/composition boundary, not treat further passive
micro-optimizations as the remaining plan's completion.


## 2026-12-07 — Bound assembly instruction metadata

The strict model facade now reads existing native SO instruction flags
and effort facts in one binding-policy lookup, instead of reconstructing
the public instruction capabilities from Python model-name/URL rules.
400 focused policy, binding, switch, cache and frozen-preamble pytest
passed against the matched assembly build; the strict metadata test
forbids portable preset and credential access. No ABI/transport or
execution behavior change. See `native_llm_service_cutover.md` for
precise evidence and remaining Stage 2 gates.


## 2026-12-07 — One detached native cold snapshot preparation

`HISTORY_COLD_RECORD_ENABLED=2` joins persisted root validation to the
exact pending table candidate. The ordinary memory restore sends the
record inventory and root once to the native table. The existing root
decoder compares the saved frozen prefix against candidate records
rather than a separately published table; an invalid root discards
the exact pending reservation and returns neither ticket nor stamp.
The facade consumes the typed cut stamp and the existing detached
conversation/summary values. Explicit missing-root migration and the
separately authenticated parked-cursor compatibility path retain their
specific contracts. The cut owner itself is prepared before live
publication as before. No new lifecycle relation or authority granted
to restored continuation data.

Actual Portal extension and exception-disabled turn-table/cold-record
drivers rebuilt. 135 focused pytest passed without skips; fixtures
fence the former Python record importer and separate root preparation,
test frozen prefix repairs and root refusal, and prove that a rejected
native root allows a new exact reservation on the same detached owner.
Both native CTests passed. Independent legacy source 27874658 compared
ordinary cold L/R repair, epoch and saved cut in a separate process:
exact match. Contract mypy on the projected build source: 120 files
clean; authoritative checkout still has the documented unrelated
execution typing failures. Actual generated relation/TLC checks:
24 reports pass (7 safety, 17 expected mutants). Turn-table driver
Memcheck zero errors and zero definite/indirect/possible loss;
4,424 reachable bytes. Existing publication topology reused; no live
activation, push or full memory-service cutover claim.


## 2026-12-07 — Native checkpoint envelope admission

`RESIDENT_MANIFEST_ENABLED=3` binds a detached native recovery command
to the actual async journal read receipt. Startup passes the packed
recovery bytes together with the authenticated sequence and stored
digest, without first decoding a Python snapshot or selecting the
compatible upgrade there. The native manifest validates the header,
exact receipt, full module set, schemas and payload object shapes,
computes the existing manifest digest and applies only the approved
historical empty-checklist addition. It retains string and historical
integer schema identities without inventing a schema for malformed
container values. It returns a detached admitted envelope; no live
module callback, reference ownership or execution action is performed
by the codec. The existing coordinator independently checks actual
module inputs, and reference protection/rebase/install order is
unchanged after admission. The explicit portable/older journal path
retains its original converter.

Rebuilt actual Portal binding, manifest/journal/snapshot drivers. 98
focused pytest passed without skips, including exact/upgrade packed
admission, opaque payload parity, foreign receipt/digest/module,
invalid payload and malformed header. Real private startup fixture
fences the old Python recovery transform, full journal DTO decode and
upgrade method for both exact and readable older schema. Foreign module
evidence is refused before reference protection, without changing the
durable head. Three native CTests passed; projected contract mypy
120 source files clean. Standalone manifest driver Memcheck zero
errors, zero live blocks (6,783 allocations/frees). No new lifecycle
topology, live activation or claim of completed owner graph.

## 2026-12-07 — Committed model catalogue and detached metadata ledger

Stage 2: model host ABI 124–126 now publishes a committed passive
catalogue view, cache declarations and public bound model policy
metadata. Native metadata reads no longer re-query model policy or
reconstruct replay compatibility. The actual replay guard remains
unchanged. The complete high-level native Model Service gate is open.

Stage 4: packed cold history import and detached envelope admission
avoid materializing the ordinary L1 recovery inventory as Python IR.
The version 3 native memory metadata owner now also consumes the
packed metadata header as a separate prepared candidate; no Python
compaction receipt DTO round-trip is necessary during native restore.
The old checkpoint schema and failure/publication contract remain.
175 focused tests, independent legacy ledger comparison, exception-
disabled CTest and zero-loss standalone Memcheck passed for the
metadata restoration slice (606c8c00). See
`experiments/native_core/MIGRATION_VERIFICATION.md` for the actual
build and earlier parity records. The Python outer checkpoint
coordinator and other full Resident completion gates remain open.

## 2026-12-07 — Native metadata ledger capture and restore

The version 4 memory metadata owner adds an immutable owning native
checkpoint capture. Native journal submission consumes that value
directly through Portal; no Python compaction-receipt reconstruction.
The existing FF storage lane and transaction remain unchanged. A later
mutation cannot change an earlier capture. Both ordinary and archive
capture and the direct detached restore are verified: 177 focused
tests, exception-disabled CTest, zero-loss standalone Memcheck, and
projected contract mypy. See the detailed evidence for ddbb2102.
This is the completed ledger boundary, not the independent Resident
graph or the remaining Stage 4 outer coordinator.

## 2026-12-07 — Prompt contribution registry ownership

Native bootstrap now binds the C++ contribution registry, with exact
native identity/order/withdrawal and Python callback binding only
(98196f0c). A real existing shutdown worker initially exposed an
incorrect adapter thread-affinity assumption; the corrected Portal
adapter uses its owning interpreter's serialized GIL and an explicitly
shared Lease, while the standalone native owner retains strict thread
affinity. No new synchronization or plugin behavior. 89 focused tests,
independent legacy registry comparison, actual private bootstrap and
shutdown, CTest and zero-loss standalone Memcheck pass.

Architecture gate rechecked: 13 passed and one original File cycle
failure. Complete SCC inventory is exactly unchanged (one 13-module
File subsystem SCC). Native registry acceptance is not a full native
Resident/architecture acceptance. Detailed evidence is in
`experiments/native_core/MIGRATION_VERIFICATION.md`.

## 2026-12-07 — Passive File contract boundary cleanup

Commit 62a18b69 moves the existing file wire aliases, logical status
and receipt handling, signed/unsigned counter bounds, registry
fingerprint/result presentation, read/write diagnostics and edit
batch-failure presentation into the existing passive
`file_tool_contracts.py` and `file_edit_contracts.py` modules.
Original imports remain compatibility aliases. No change to routing,
authorization, file mutation, transport or actual asynchronous
operation behavior. No new exported file-core module is required;
the unrelated pending export-list edit is preserved.

An AST comparison against the preceding source confirms all 17
relocated functions/classes are identical after exact symbol renames.
The original import test's full SCC walk shows **13 nodes / 44 internal
edges → 9 nodes / 21 edges**. The file registry, native file commit,
native file I/O and native file read adapters are no longer in the
cycle. The remaining SCC contains file_edit, file_read, file_write,
native_file_async, native_file_mutation, native_file_operations,
native_file_registry, native_file_text and native_logical_state.
These are genuine remaining implementation dependencies, not hidden
under TYPE_CHECKING.

141 focused portable file and passive contract tests passed, including
independent pinned Python 27874658 presentation/fingerprint parity and
explicit preservation of failure and uncertain submission extent.
The repository architecture gate remains 13 passed / 1 failed; the
remaining actual owner cycle is still reported. Authoritative domain
mypy still reports the same three pre-existing file-service errors
in native_logical_state.py and native_file_registry.py. No C++ build,
state topology change, deployment or full gate claim.

## 2026-12-07 — Fully detached native checkpoint ledger recovery

The version 5 manifest now separates the packed L1 record inventory
and the packed Memory ledger before the module shell crosses Portal.
Only the small history cut descriptor remains in the memory shell.
The version 5 ledger owner directly prepares the detached bytes,
refuses duplicate L1/root ownership and retains the prior schema
and retired-projection checks. Original reference protection and
publication ordering are unchanged. Together with the earlier native
capture value, the ordinary ledger read/write boundary no longer
materializes Python records. 183 focused tests, independent legacy
wire parity, two CTests and zero-loss standalone Memcheck passed
(d2645524; exact build in MIGRATION_VERIFICATION.md). The outer
checkpoint coordinator, actual standalone full-turn graph and
remaining stage gates are still open.

## 2026-12-07 — Complete committed public model metadata

Model-host ABI 127 now publishes the complete public metadata display
with its bound instruction/effort/replay facts. A metadata read no
longer consults the Python endpoint resolver or derives policy.
Open catalogue JSON and configured limits remain lossless; actual
provider/replay admission is unchanged. 391 focused tests, 320 shape
corpus tests, independent pinned legacy parity and native CTest/
Memcheck passed; generation replacement verified in a focused rerun
(290d2131). The full high-level native Model Service owner/cutover gate
is still open.

## 2026-12-07 — Public model catalogue inventory ownership

Model-host ABI 128 completes the passive committed public model
inventory alongside the detailed metadata receipt. Python now decodes
a display-only DTO from the native catalogue owner, without joining
its resolver inventory. No URL/credentials or usable endpoint binding
cross the display contract; actual admission is unchanged. 405 focused
tests, 320 shape tests, four final targeted cases, independent legacy
parity, CTest and standalone zero-loss Memcheck passed (75ca3f97).
The File SCC remains unchanged at 9 nodes / 21 edges. Stage 2 actual
high-level native service and remaining independent Resident gates
remain open.

## 2026-12-07 — Native checkpoint recovery codec composition

Implementation acd7eae1. Packed whole-snapshot preparation, detached
record preparation and original reference-inventory decoding now reside
under History, rather than the Portal binding. The Python edge continues
to forward its original owning input and preserves the existing failure
precedence and publication ticket; the native caller can pass the typed
root value without a JSON text roundtrip. No disk or ABI change.

The independent exception-disabled C++ turn-table executable now has a
checkpoint owner graph test. It uses an actual encrypted v2 base/delta
journal, manifest admission, detached Memory metadata owner and actual
History table owner, without importing or linking Python. It compares
the prepared native root, tokens and published record bytes against the
existing text adapter, checks packed preparation/abort, and rejects
authenticated invalid cut and invalid ledger snapshots before publication.
It also refuses a second restore into a nonempty table.

This is a native cold-data composition test, not the final native
resident startup. The actual Python checkpoint coordinator still owns
the surrounding reference protection, module preparation/installation
and service startup. Their migration and the full phase 4 acceptance
remain open.

## 2026-12-07 — Detached prompt provenance

Implementation 15dee4c6. Skill ID/title and prompt contribution display
provenance are physically owned by the typed History-side conversation
record instead of the general message metadata. A bounded field enum and
sparse owning values preserve the old record, including noncanonical
legacy JSON spelling; ordinary messages allocate no provenance vector.
Model equality ignores these owner annotations. No change to source
tool-call identity validation, authored-context predicates, user content,
model policy, or tool execution.

Same-layout and previous-layout image verification, all four real shape
images/corpora and L/R cache/wire checks passed. A different provenance
record produces byte-identical wire; repeated identical selections reuse
the frozen L. New ABI 92 / shared IR SONAME 32 / host SONAME 129.
Remaining typed owner controls and independent service composition still
open; no production activation.

## 2026-12-07 — Complete native packed HistoryRoot detachment

Implementation 7c762f06. The native manifest now detaches the entire
Memory payload into three owning packed values: records, ledger and
optional HistoryRoot. The module shell contains no Memory payload.
The actual normal restore passes root bytes directly through Portal
into the private History table; the prior detached-root JSON text
method is removed. Explicit whole-value cold compatibility retains its
established converter. The old Python identity spelling
(str(value or "").strip()) is reproduced in C++ using the single
existing legacy display codec, extracted from the Identity owner into a
shared persistence codec. Both consumers reuse the same implementation.

Manifest version 6 / History cold record version 5; no journal schema or
model-image ABI change. Targeted legacy coercion cases include absent,
null, boolean, signed/integer boundary, float spelling, whitespace,
Unicode text, arrays and dictionaries. Unknown or malformed cut fields
still refuse at the native candidate. The complete native cold fixture
and a real private legacy/native socket restart have passed.

The outer RuntimeSnapshotCoordinator and remaining module callbacks
still need native composition. This is not an independent full native
resident startup or production activation.

## 2026-12-07 — Typed original checkpoint reference receipt

Implementation 04a28453. Original historical message scanning now owns
typed ToolResult references and exact raw metadata values in a single
native inventory. The canonical native recovery receipt deduplicates
in first-position/last-value order and publishes typed values through
Portal, without constructing a JSON reference list or requiring
ResultSnapshotRef.from_dict on the normal path. Only noncanonical
historical values retain the established cold conversion. Existing
replay identity checks and result-store protection contracts are
unchanged, and arbitrary structured/text paths still convey no reference.
Manifest feature 7. No disk or model image ABI change.

The next enclosing migration remains the actual runtime owner
composition, not further tuning of the packed reference read.

## 2026-12-07 — Native History continuity identity ownership

Implementation a66dcaf3. The published native TurnTable now owns the
compact summary turn/source identity and exact record token. The index
is prepared and published with the same existing table ticket across
append/replace/replace-all/compact and cold recovery. It cannot change
during prepare or abort. The Python L1TurnStore's Continuity object is a
presentation cache keyed to that native identity, not a parallel selected
record owner; direct native publication is visible without updating
Python selection state. Legacy portable L1 selection and explicit
summary/replay validation retain their existing behavior.

History cold-record feature 6. Native postcompact request projection,
record import, archive, native table and private restart validations
passed. Full independent continuity rendering and outer Memory/Turn
service ownership still remain; no release or activation.

## 2026-12-07 — Native summary presentation

Implementation c54e4403. Exact summary record reads now produce a
typed native presentation at the committed turn/source/token. The
frozen model projection and presentation use the same native trimmed
text and continuity wrapper implementation. Native cold restore
receives the same presentation directly and no longer reconstructs
a full Python LLMMessageIR for the summary; an unchanged cached
presentation needs no record materialization. The legacy DTO edge
preserves metadata value coercion and the existing replay validation,
including malformed-window refusal and separation of provider
diagnostics. Portable behavior remains unchanged.

History cold-record feature 7. Native identity/presentation and
postcompact L/R regression passed; outer Memory and full independent
resident composition remain open.

## 2026-12-07 — Native L1 prompt section and instruction ledger

Implementation 5938bb0e. Prompt surface contract 2 now compiles the
ordered native layout, candidate placements, public section inventory,
history-state identity/ordinal rows and cold system/developer instruction
groups in one operation. The Python edge couples only the opaque state
value to its original ordinal and applies the existing owner-local alias
projection before rendering the native groups. A warm compile admits no
instruction bodies and returns no instruction groups. Older incomplete
surface contracts are explicitly refused at binding construction.

The frozen preamble ownership and cache-epoch policy are unchanged;
plugin contributions, opaque state and alias projection retain their
existing interfaces. Native/portable prompt regressions and private
resident restart passed. Outer runtime composition and effect ownership
are not closed by this change.

## 2026-12-07 — Independent native cold Memory/History composition

Implementation fcb9667e. The real independent startup entry now links a
native detached recovery composition (pal_native_cold_restore) when the
full owner and checked IR profile is selected. It shares the read-only
authenticated journal receipt, manifest admission and packed History
codec. It constructs the actual resident-affine TurnTable, Memory
metadata ledger and Jacquard CutAuthority under one detached owner
candidate, checks the exact original reference inventory and registered
replay identities, and retains the other module state as an opaque shell.
When the historical payload has no saved cut, the private table provides
the closed prefix and the existing generated promotion transaction
provides the initial cut. No new state relation.

Typed refusal does not return a candidate. Noncanonical historical
result references still require the existing explicit legacy conversion;
the independent path refuses rather than silently discard or coerce
them. The reference inventory does not grant access or substitute for
the live transaction's existing reference protection.

The actual independent executable now exposes read-only preparation
against an explicitly supplied expected descriptor inventory
(`check-restore`). New base/delta fixtures exercise the old and saved
cut, invalid cut/ledger/manifest, absent journal and immutable evidence;
the owner graph additionally verifies exact cut/table identity and
canonical/noncanonical reference and replay identity receipts.

Native-only Release configuration with APP/LIVE/HTTP disabled and
the pinned owner dependencies built and passed the private CLI fixtures
with invalid Python paths. The existing minimal bootstrap profile
continues to pass. The Python outer restore coordinator, global
reference protection/publication, other module payloads, full resident
startup/turn/shutdown and final release gates remain unclosed.

## 2026-12-07 — Independent actual ModelHostPort build and consumer

Implementation 1fae21fc. The native FF/Portal model host shared target is
no longer conditional on BUILD_LIVE (the CPython bridge). With IR and
HTTP enabled, the same model host/service ABI and typed IR dependency
are available to independent native owners. The normal Python extension
links this exact target; the standalone driver now also invokes the
actual ModelHostPort and no longer compiles its own host lane or
request-policy translation units.

The new ordinary model-only generation fixture authors native
ActiveInput directly, commits catalogue/effort/history rules, prepares
the retained native request and budget, submits using the exact measured
active pin, and observes the real shape response. Stale configuration
and omitted measured active pin refuse before submission; exactly one
request reaches the private provider with the expected text and output
budget. No request JSON/portable model construction on the C++ caller
side. The existing Portal fixture now verifies owner metadata is not
part of the provider document, consistent with the earlier dual-track
IR change, while still refusing an incorrect expected wire.

Independent native build with APP/LIVE disabled, real synthetic provider
tests, prior native socket/restart dogfood and focused regressions passed.
The full native runtime graph, Python LLMRuntime outer orchestration
and final phase-2 generation/compact/switch acceptance remain open.

## 2026-12-07 — Native nonblocking model operation receipts

Implementation 0c0942e9. The actual ModelHostPort now exposes a native
typed begin/take operation contract for catalogue preparation, retained
generation, observation, cancellation, close and qualified acceptance.
The operation crosses the existing bounded FF lane and returns the
same typed value as the synchronous compatibility method. The shared
catalogue preparation and retained projection/admission functions
remain the only operation implementation.

A native consumer owns lazily provisioned persistent SPSC receipt
channels (bounded by host capacity), each with a wake descriptor and
host-incarnation/slot/operation ticket. Existing generated
ModelObservationSlot transitions and the exact producer-join rule
remain authoritative. Reuse waits for both take and final producer
access; refusal creates no work or receipt. Foreign thread, cross-host,
stale ticket, saturated credits and unread shutdown receipt are
explicitly observed; destruction reports an abandoned receipt only
after the producer joins.

The real independent C++ libuv consumer now exercises ordinary and
SSE text generation, typed stale catalogue/input refusal, cancellation
before provider submission, terminal join and lost-consumer evidence.
The existing Python bridge still consumes the synchronous/poll
compatibility surface; no policy, tool, credential or external
authority change. Generated relation conformance and four bounded TLC
models (including the new reusable slot/shutdown guard companion)
passed; the missing producer-release admission mutant produces the
expected counterexample.

No full independent resident/TurnProgram integration or final
cutover claim. The next layer still needs to connect this nonblocking
native model operation contract to the native consumer/effect loop.

## 2026-12-07 — Native Memory checkpoint writer

Implementation 1fcd80df. Native CutAuthority now owns the complete committed
checkpoint facts, including the diagnostic identity/phase of an active
compact run, independently of Python facade state. The existing facade
consumes that same typed receipt through Portal.

The independent native Memory graph can now capture and persist its own
cut, metadata ledger and history revision cursor through the actual
asynchronous FF journal lane. Its exact authenticated read binds the
restored table identity; stale graph, unobserved write and wrong receipt
are refused. A clean durable/no-op receipt advances the candidate cursor;
failed/stale receipts invalidate the observation rather than retrying.
Fresh private Memory-only fixtures exercise authenticated base, delta,
no-op, restart, stale writer and abandoned compaction diagnostics. The
writer refuses reference-bearing points until the existing result
protection owner joins the full checkpoint transaction.

Focused regressions: 354 pytest, rich CTest 6/6, independent CTest 1/1,
domain mypy 120 sources, generated journal relation checks, seven TLC
models and fourteen expected guard mutants. Independent native Memcheck
has zero loss/access errors; private socket/restart synthetic conversation
also passed. The independent graph is still not the full resident module
coordinator. No live activation, dispatch contract or sidecar change.

## 2026-12-07 — Native retained History/Prompt/Model composition

Implementation 30f8a917. A History owner projection now returns the active
record's exact committed prompt epoch, cached settled sealed batch series,
and native active input. An R-only mutation reuses the stable selection;
closed publication invalidates it. The native Prompt projection supplies
the model catalogue measurement and retained opening from the same pins,
with current table/selection/active-token validation and typed refusal
for stale history or mismatched catalogue/active pin. Count/compact and
model refusal receipts are preserved for the enclosing owner.

The independent exception-disabled C++ consumer now connects real
History, ModelHostPort and MemoryCheckpoint owners via actual FF/libuv
receipts. It tests ordinary JSON and SSE, user clarification superseding
an unsubmitted measurement, warm stable pin reuse, terminal text
publication, encrypted checkpoint, owner teardown, authenticated restore
and the next request with the original prompt/history. Two actual
provider requests, no request JSON or Python business objects supplied,
no CPython link and no tools exposed. The main resident TurnProgram,
full model transactions and plugin contribution integration are not yet
switched to this independent composition.

Focused rich regressions 353 passed, rich CTest 5/5; independent focused
5 passed and CTest 2/2. Actual TurnPublication generated relation and
five bounded companion models, fifteen expected mutants. Native SSE
restart Memcheck zero loss/access errors. No change to external tool or
plugin authority, no live activation.

## 2026-12-07 — Native prompt epoch composition

Implementation 3118f38c. The actual exception-disabled
pal_native_prompt_owner library now composes Layout, L1 surface,
native render and History prompt plan from typed authored contributions.
It derives the epoch from the committed CutAuthority incarnation and
left generation, and obtains the table preamble identity without a
compatibility JSON read. Cold preparation transfers a sealed message
batch directly to the existing native prompt publication plan; warm
preparation needs no fixed system/persona bodies. Changed developer
guidance advances native R context, not the fixed prompt. Runtime
reminder placement is an explicit input from the bound strategy.
The existing result-protection and table publication contracts remain
authoritative; revalidate the exact cut/record observation before commit.

The independent real Model/History/Memory consumer now uses this actual
library instead of fixture-authored prompt metadata. Cold abort, warm
reuse, changed guidance, deferred persona, unchanged epoch on promotion,
stale candidate on cut generation change and explicit reminder placement
passed. The cut-generation fixture exercises detached cut authority,
not physical compact installation. Both JSON and SSE encrypted restart
sequences match the fixed instruction bytes from an independent pinned
legacy renderer subprocess.

303 rich focused pytest passed, rich CTest 5/5; independent selected
5 pytest, CTest 2/2, and separate legacy comparison for both JSON/SSE.
Generated Cut/TurnPublication conformance, three bounded TLC models and
five expected mutants. Memcheck zero lost bytes/access errors.
Existing repository guidance tests passed; plugin callback collection,
full native TurnProgram/compact integration and final runtime graph
remain open. No live activation or external authority change.

## 2026-12-07 — Native ordinary dialogue owner

Implementation e5e0cb3e. The actual independent exception-disabled
pal_native_dialogue library uniquely owns ModelHostPort, MemoryCheckpoint
and the detached native Memory graph. It consumes authenticated startup
receipts (native identity creation only on absence), refuses unresolved
active/reference-bearing recovery, and composes native History opening,
Prompt epoch, retained model preparation, generation/observation/join,
History closure, closed prefix promotion and incremental checkpoint.
The embedding loop receives exact session/operation wake tickets; the
test harness no longer implements these business transitions. Native
DialoguePhase is generated by Jacquard.

Explicit user clarification before submission publishes native R first;
the old measurement is joined before remeasurement. Stop before
submission or at the terminal model boundary closes an interrupted
record. Only joined ordinary text is accepted; no tool surface, no
automatic subsequent generation. Clean persistence is required before
another turn. Business, cleanup and persistence failures, provider
extent, joined stream, memory closure and saved point remain separate
typed facts. A stale journal preserves the other writer's durable head
and fences the owner.

Actual private JSON/SSE dialogues, restart and failure sequences pass.
The latter covers stale catalogue, stop before and after submission,
provider refusal, unsolicited response refusal, subsequent explicit
text, duplicate input and stale epoch. Independent active-history
recovery and concurrent journal conflict also pass. Rich focused
317 pytest, 7 CTest; independent four dialogue pytest and active
restore CTest passed. Generated DialoguePhase conformance and two
actual TLC models with five expected mutants. Valgrind on stream and
failure sequences found zero loss/access errors. No CPython link.
This does not complete production Resident/TurnProgram integration,
bound endpoint/configuration composition, count/compact, extension
lifecycles or Bunshin. No live activation.

## 2026-12-07 — Native model and effort control

Implementation 956bb4fe. The independent Dialogue owner now composes the
actual asynchronous Model settings/read, effort and selection
transactions. Read-only switch advice uses its retained closed History
and committed Prompt preamble; advice requiring compact cannot confirm.
Compatible advice returns an exact one-use confirmation ticket, which
an admitted intervening turn/control or catalogue change invalidates.
A confirmed selection uses the actual SQLite CAS/Model access
transaction; uncertain or refused commit requires fresh settings capture.
Bound ordinary generation admits the active endpoint and resolves the
configured strategy effort, ignoring a stale caller effort override.

The private integration exposed a catalogue/shape binding inconsistency:
the same-model cross-endpoint advice could accept replay which the
converter then refused. The host now derives cold replay bindings and
aliases from the same actual catalogue authority, with exact mount
identity and explicit conflicting-options refusal. No request admission
relaxation or automatic resend.

Private controls, actual B/C compatible switch and A cross-shape
compact-required advice, stale confirmation, wrong route, conflicting
mount options, /think effects, failed external CAS and encrypted restart
pass. Rich focused 322 pytest and 6 CTest; independent 5 dialogue plus
3 typed model pytest, 3 CTest. Generated phase conformance, 3 actual
bounded TLC models, 9 expected mutants. Unsuppressed Memcheck zero loss
and access errors. Model host SONAME 130. These are actual domain
transactions, not yet production control registration or a complete
independent runtime. No live activation.

## 2026-12-07 — Cold catalogue mount ownership

Implementation 66a520ca. Independent Dialogue now requires complete cold
mount source declarations in its catalogue candidate. The actual Model
ConfigurationService validates endpoint/model/shape identities, structural
source fields and replay options before committing. The new ordinary
retained opening carries no MountRequest; the actual Model FF lane
resolves an immutable source by its exact owner/generation/digest and
passes it through the existing retained generation and SO registry.
Explicit catalogue-bound mount requests must also match the committed
source. No parallel implementation or transport path.

The updated private control fixture proves conflicting cold options
refuse without writing a failed dialogue record; committed catalogue
replacement uses the new header on the next actual provider request
and on authenticated restart. Independent candidate tests cover absent
source, mismatched model, invalid options, conflicting replay policy,
uncommitted candidate, wrong owner/digest, replacement and removal.
Rich focused 89 pytest, 5 CTest; independent 10 focused pytest and
4 CTest. Memcheck zero lost bytes/access errors. No new state machine
or change to the previously verified generated relation. Host SONAME
131. Cold deployment still supplies declarations and actual SO admission
occurs through existing lazy registry binding. Native persisted policy
decoding, access descriptor ownership and production Resident wiring
remain open. No live activation.

## 2026-12-07 — Bound native selection access

Implementation a39dc7e8. Native Dialogue catalogue candidates now bind
both mount and existing cold access descriptor. Candidate validation
ensures that access refers to the same assembly, URL, endpoint, model
and shape. Switch advice carries only the user-selected target,
generation/digest and effort, not the access descriptor. Its actual
admitted replay policy supplies the exact owner binding retained in
the one-use confirmation permit. The Model lane joins the same existing
selection transaction and SO access behavior using the committed source.
A conflicting explicit access descriptor or foreign binding refuses
before any access or settings effect. Bound preparation/advice also
derives the model hint from the committed policy rather than caller data.

Independent actual dialogue/prompt 7 pytest, 5 CTest; rich focused
104 pytest (43 drivers and 61 settings/catalogue/selection/strict edge),
6 CTest. New actual host refusal fixture verifies descriptor mismatch,
foreign binding, and that an exact source reaches the real settings
guard. Cold conflicting URL refusal, compatible switch, hot source
replacement, persisted effort and encrypted restart pass. Memcheck
zero lost bytes and access errors. Host SONAME 132. No new state machine;
existing bounded phase and control properties remain applicable.
Native persisted endpoint decoding and final production composition
are still outstanding. No live activation.

## 2026-12-07 — Native persisted endpoint declaration inventory

Implementation 86594d24. The actual ModelHost port now reads and decodes the
stored endpoint rows on its existing SQLite owner lane. Typed identity,
capacity, vocabulary/modalities, native image declaration and replay
aliases are checked in the complete candidate; failure returns no
partial inventory. The original persisted row is retained exactly.
The capability document's five discovery-only keys remain opaque, while
all other members enter the strict request policy DOM without omission
or loss. A compile-time cold member capture reuses the actual bounded
JSON grammar, preserving arbitrary number lexemes without affecting
the typed scanner. No provider policy inference, access, mount,
settings write or catalogue publication takes place during this read.

Private actual database with all four shapes, separately pinned legacy
repository/spec and current additive declaration fields match. Invalid
opaque grammar, escaped duplicate member names, malformed Unicode,
unrepresentable active policy, image names, aliases, capacities and
effort return exact refusal. Wide discovery numbers beyond double
range remain byte-exact. Independent 93 focused pytest, 220 offline
SDK shape/DFA records, 5 CTest; rich 190 focused pytest, 5 CTest.
Memcheck on valid and refused reads zero loss/access errors. Host SONAME
133, additive IR symbol with unchanged value/image ABI. No new state
machine. The decoded inventory must still be consumed by the actual
assembly policy compiler and bound catalogue publication to complete
native endpoint startup. No live activation.

## 2026-12-07 — Native selected assembly policy inventory

Implementation c23563e9. The actual Model port now consumes its typed
persisted declarations and the trusted deployment shape/assembly/
strategy artifact inventory on the existing lane. Exact endpoint image
selection is required, including agreement with a persisted explicit
image declaration. The loader checks actual assembly entry, ABI and
registered identity before constructing the selected descriptor; the
SO's strict describe_binding and typed descriptor checks own policy,
with actual physical capacity and effort vocabulary validated. The
complete inventory is returned or a typed refusal with no partial
rows. No transport/access invocation, settings write or catalogue
publication occurs in this read.

Replay origin matches the independent legacy JSON/ASCII/SHA256
encoding (and the later explicit image replay contract). Exact raw
declaration and semantic model policy stamps are separate: metadata/
discovery-only edits change the raw stamp but not the model policy
stamp, while image revision changes the affected binding identity.
All four shape declarations, real SO route/effort facts, missing/
duplicate/conflicting registration, wrong image kind and wrong assembly
identity, invalid actual effort/physical budget and unknown policy
refusal pass. Independent 9 pytest and 6 CTest; rich 417 focused pytest
and 5 CTest. Memcheck on complete/refused selected descriptor reads
zero loss/access errors. Host SONAME 134, no image/IR layout changes.
Full native bound catalogue publication from these actual policy
records, including cross-endpoint replay and exact mount/access facts,
remains open. No live activation.

## 2026-12-07 — End-to-end persisted native model catalogue

Implementation 2d0565ec. The selected assembly now emits its actual
data-only cold plan (existing access references, cache mount options,
instruction/history/recovery facts and reviewed replay family).
The common native compiler combines that policy with stored rows,
trusted deployment registration and exact replay identity, including
current endpoint precedence over historical aliases. All three actual
SO descriptor identities/ABI are checked cold. Candidate creation
produces the complete bound HostEndpointFacts and mount/access;
publication uses the existing Model owner generation transaction,
without caller-authored facts, per-turn paths or provider switches in
the common compiler. An exact catalogue binding query returns the
committed identity to the native consumer.

The independent actual DialogueOwner now configures its existing
secret store, reads SQLite, compiles SOs, commits the persisted
catalogue and captures actual settings/binding. Private synthetic
provider sequence completes two ordinary requests, changes effort
high, explicitly confirms a compatible selected endpoint/low effort,
then restores encrypted history and selection across process-owner
restart. Exact prior prefix and actual synthetic authorization header
are verified, no tools or implicit generation. Actual persisted
catalogue replay relation matches pinned legacy same-model,
reviewed GPT family, credential boundaries and historical aliases;
invalid candidate preserves committed generation and stale replacement
refuses. Independent 11 pytest, 220 SDK/DFA tests, 6 CTest; rich
419 focused pytest and 6 CTest, generated phase relation and actual
TLC 3 models/9 expected mutants. Unsuppressed Memcheck zero loss/access
errors. Host SONAME 135, image ABI 93 (all relevant SOs rebuilt), IR
SONAME 32. Full native production executable startup composition,
compact and remaining production stages are still open. No live
activation.

## 2026-12-07 — Standalone native ordinary dialogue executable

Implementation e302f9df. Optional `pal-native dialogue` now links the
actual native Dialogue/Memory/Prompt/Model owners in the independent
APP/LIVE-off exception-disabled build. A trusted explicit deployment
manifest registers actual shape/assembly/strategy identities; stored
endpoint rows, credentials, selected model and effort are owned by the
existing native catalogue and settings transactions. Startup refuses
malformed deployment/configuration and non-Memory-only recovery.
The explicit human stdin consumer waits for exact native fd/ticket
completion via libuv; no business transition or provider response
interpretation is duplicated there. Model/think controls use the existing
native advice, one-use confirmation and storage CAS, and ordinary replies
are emitted after physical join and durable closure. No tool surface,
implicit compact or retry. The private-root directory lock is only for
this executable, not a cross-Python runtime arbitration claim.

A real private executable subprocess (not a driver) exercises cold and
warm read-only switch advice, discarded/consumed confirmation,
high/low effort, explicit compatible selection, two successful requests
against a synthetic localhost provider, exact stable earlier prefix,
authenticated checkpoint/restart, oversized stdin rejection and a 429
terminal failure without resend. Minimal diagnostic-only build retained.
Independent 7 focused pytest, 6 CTest, minimal 2 CTest, six invocations
under unsuppressed Memcheck: zero definite/indirect/possible loss and
zero errors. No new Jacquard topology; prior actual TLC evidence remains
applicable to the unchanged owner. No CPython dynamic link. This is
ordinary text startup, not the full production resident, compact,
extension/tool or channel lifecycle acceptance. No live activation.

## 2026-12-07 — Native compact capture from real closed history

Implementation 38b16af3. The actual independent DialogueOwner now
captures the compact source using its own cut/epoch and sealed fixed
preamble, not caller-provided stable JSON or a compatibility serialization
digest. Source L and capture-time successor R reuse existing sealed
ranges; the same native projection implementation backs the separate
legacy JSON facade. Exact native source validation also fences header
revision/state/metadata because archive visibility and compact exclusions
depend on it. Old message-only validation remains the old facade contract.
A source receipt is read-only, carries no run/install/submit authority,
and R must be refreshed at install.

Private actual persisted dialogue/restart exercises empty refusal, exact
preamble/part memory identity, repeated captures without generation,
closed L vs R on a restored two-turn table, metadata-only source change
refusal despite matching original message proof, and changed cut refusal.
7 dialogue pytest and 7 focused CTest (turn table/checkpoint graph,
prompt epoch, restore and CLI cases); actual persisted driver Memcheck
zero definite/indirect/possible loss or errors. No new generated topology
or provider/ABI changes. Compact model operation, durable archive
staging/reconciliation and install remain open. No production activation.

## 2026-12-07 — Compact archive stage owned by native Memory storage

Implementation 3a8c62d8. The existing independent MemoryCheckpoint owner
now accepts an exact native frozen history proof and committed cut plus
the current READY run/candidate. Bound table, authenticated checkpoint
observation, current run, generation and native message/header proof are
checked before any archive effect. The actual native archive projection,
redaction, timezone/range reference and prepared encrypted outbox body
travel to the existing FF archive slot; the Memory storage owner does
not depend on Prompt or Python. The exact ticket joins the physical
transport and durable archive receipt before the exact source/run/
candidate/sequence/header evidence is returned. Failed or uncertain
extent supplies no successful stage evidence. Journal read/save and
archive stage/close retain the shared single-flight admission.

Actual private persisted dialogue restored from sequence 2; absent/
RUNNING/wrong-candidate/stale cut/stale pin/invalid timezone refusals;
filesystem obstruction yields a real not-applied archive error, followed
by explicit restaging after the known failure is removed. The correct
ticket joins the committed encrypted four-row archive, verifies authored
content and exact source identity, and leaves the two history records,
journal sequence and daily calendar untouched. Wrong/stale tickets and
overlap/close refused. Seven dialogue pytest and eight selected CTest;
Memcheck zero definite/indirect/possible loss or access errors.
No new state topology; actual existing storage slot relation unchanged.
Native compact model operation, atomic seed/cut installation and
checkpoint-bound archive reconciliation remain required; staged evidence
is not a history-removal permit. No production activation.

## 2026-12-07 — Native compact text installation and resumed continuity

Implementation bd5b0768. The actual Memory checkpoint owner retains its
successful exact archive stage evidence. The existing native semantic
checkpoint validator binds the text document digest to the current READY
run/candidate. Compact installation checks that evidence, exact source
cut and header proof, closed graph and absence of result/artifact owners.
The typed native seed uses the existing Table compact-prepare/publication
implementation, preserves R nodes/tokens, prepares the actual metadata
ledger including context epoch and compaction receipt, reserves the
generated cut, and publishes the table/cut/metadata in one non-awaiting
owner section. The subsequent native FF checkpoint admits separately;
in-memory/partial publication and durable save receipt are distinct.

Actual independent private fixture rejects missing archive, invalid
document and changed candidate without modifying history; successful
archive/seed/cut/metadata/checkpoint replaces two old turns, restores
the typed text summary and archive reference from authenticated sequence
3, then native model/think settings and third ordinary model request
resume through sequence 4. This actual dogfood caught the old settled
projection's deliberate summary exclusion without the Python seed
contribution. Native Prompt generation and switch advice now consume
one existing cached L-owned continuity seal, after fixed preamble.
The actual completion shape coalesces adjacent user messages in wire
encoding, but the sealed summary and new R remain distinct IR; prior
full old text is absent and the summary appears exactly once. A detached
partial-L table fixture verifies R survives with exact record token.

9 focused pytest (7 dialogue, 2 Prompt/Model) and 9 CTest pass. Actual
Jacquard compact-run verification: 4 safe models including new
CompactInstallDurability composition with generated table/cut/run/
journal-slot relations, and 7 expected mutants. Runtime tests verify the
actual payload guards, independent of the abstract model. Unsuppressed
Memcheck on real private compact/install/restart and ordinary dialogue:
zero definite/indirect/possible loss or access errors. Summary candidate
document in this fixture is supplied directly, not generated by a model
compact call. Actual model compact dispatch, opaque window installation,
compact checkpoint failure-path orchestration and authenticated archive
reconciliation remain open. No production activation.

## 2026-12-07 — Authenticated checkpoint-bound native archive reconciliation

Implementation c5accfa3. The independent Memory checkpoint owner
retains the exact joined table cursor and cut; current native restores
keep their own key baseline until a joined save. Legacy synthesized
cuts/upgraded snapshots never authorize archive effects. The native
archive membership capture shares the existing cached per-record
identity projection without checkpoint/body serialization or facade
JSON. Current binding requires the exact table keys/cut and no active
compact run. The existing FF archive slot accepts a typed bound task:
its producer authenticates the actual journal head against its exact
cursor and holds the existing shared core-directory fence through the
archive effect. Transport, checkpoint guard/release and partial archive
receipts are separate; stale authentication refuses before effects.
Single active runtime ownership is still required throughout a full
compact stage/install sequence; this is not a cross-runtime compact lock.

Real private reconciliation exposed a second old compatibility edge:
without the history layout marker, ordinary archive staging silently
authored a legacy-format record. Native current-only stage now admits
the existing daily-layout marker or initializes it atomically (no-replace
and fsync) only when there is no prior archive/layout/migration/cursor
evidence. Existing/unfinished old layout and legacy staged records refuse
explicitly; legacy APIs retain their separately selected cold contract.

Actual private fixture joins compact checkpoint 3, proves competing core
lock busy/refusal, advances an external private journal writer to 4,
refuses stale bound effects before modifying the retained outbox,
reauthenticates, physically fails calendar publication and explicitly
reconciles successfully. Four original daily rows appear exactly once,
the archive outbox retires, repeated reconciliation changes no bytes,
and actual compacted native dialogue resumes with checkpoint 5.

Independent 9 pytest and 9 CTest; rebuilt rich extension 169 focused
legacy/native storage/archive pytest and 4 selected CTest. Actual
journal/slot suite 8 safe models and 17 expected mutants, including
ArchiveCheckpointFence and stale-head, unguarded-effect/writer mutants.
Memcheck actual dialogue/compact/archive/restart zero definite/indirect/
possible loss and access errors. No provider/model ABI change.
The Memory archive lifecycle is composed; actual model-generated compact
candidate/opaque install and DialogueOwner orchestration including
startup/archive recovery and failure boundaries are still open. No
production activation.

### Native semantic checkpoint generation (ordinary dialogue subset)

The persisted endpoint catalogue now retains the compact mode declared by
the selected assembly SO, together with a cold upper bound for the visible
checkpoint estimate. The same generation/digest/owner binding exposes the
mode to the compact caller. It does not infer a strategy from the shape
or model name in the resident. A semantic request uses the actual detached
frozen L seal and one newly encoded instruction message, with an empty
tool surface and a separate compact scope. Native host preparation retains
the exact detached seal and checks the selected route again at opening;
a mismatched seal refuses before provider submission. The summary is
admitted only after a completed ordinary assistant text response and
physical close, and is validated against the existing portable checkpoint
schema and the estimated visible bound before it can become a candidate.

The private integration fixture now obtains its candidate through the
actual selected semantic-compact SO and FF model host, rather than
supplying a candidate document in the test driver. The actual fixture
checks the exact preceding L on the wire, one appended compact instruction,
no tools, current effort/credential, archive/install/reconciliation and
another native dialogue after restart. Opaque strategy selection is
independently compared against the pinned Python model adapter across the
persisted catalogue. This is an explicit human-requested ordinary-text
composition, not live slash-command wiring or general task compaction.
No reference-bearing history, opaque compaction execution, or automatic
compact/retry policy is admitted by this entrypoint. The visible bound
is an estimate, not a provider-token guarantee.

Independent 11 focused pytest and 5 selected CTest; matching rich host
and extension 402 focused model-contract pytest. Actual standalone and
rich artifacts link model host SONAME 136. Memcheck of the actual private
generation/compact/archive/restart lifecycle: 0 definite, indirect or
possible loss; 0 access errors, 3,788 reachable bytes. No new transition
topology; the existing generated compact and archive relations are
unchanged. No production activation.

### Actual standalone DialogueOwner semantic Compact and startup recovery

The independent executable now routes explicit human `/compact` to
its owned native lifecycle instead of a driver stitching components
together. Generated DialoguePhase exclusivity covers selected binding,
preparation/open/observe/physical join, archive stage, table/cut
installation, encrypted checkpoint and checkpoint-bound reconciliation.
All pending operations retain their exact receipt identity. An invalid
candidate after physical join closes the run and preserves the history
and checkpoint. Archive/install/save failure fences further admission,
and incomplete reconciliation cannot appear successful merely because
its lower receipt code is OK. Current native startup joins authenticated
archive debt before Ready; legacy/synthesized cut migration remains an
independently selected cold path.

Actual standalone fixture:
empty/summary-only compact refusal, invalid model candidate, success,
restart, another ordinary turn, second compact and another restart.
Old/new summaries occur once at the appropriate boundaries, old retired
history is not replayed, and four unique original daily message IDs
remain after two compacts. An actual native owner test obstructs the
calendar after archive stage/installation admission, observes durable
checkpoint 2 and failed reconciliation, observes a second startup
refusal with the obstruction intact, then removes it and recovers the
archive exactly once at startup without any model resubmission. It
continues ordinary dialogue and checkpoint 3.

Local standalone/fixture acceptance is distinct from the production
entrypoint, which remains unactivated. This stage changes no model
host/image ABI. The remaining production graph gates and opaque compact
strategy are not claimed complete.

### Native model-host opaque compact program

The actual native async Model Host now exposes a catalogue-bound ordinary
text opaque compact request. The selected assembly's committed mode,
mount, replay origin and configuration/image digest remain model-side
facts. The new native route retains the exact detached L seal inside the
measured attempt, not merely a caller-supplied copy of a projection
descriptor. The marker identity is the bound native assembly digest;
Unicode 15.1 decimal ranges are a compiled native constant. No CPython
adapter identity, Unicode scan or provider request assembly is needed.

The bound async advance reuses the existing generated CompactAdmission
program and physical carrier/receipt ownership. It refuses replaced
source seals (including simultaneous seed and layout substitution),
wrong mode, tool-bearing source, nonempty tools, ordinary generation
with the auxiliary seed, early progression and unsolicited tool
exchange in the ordinary-text opaque result. On success it joins
source count, compact request and exact successor count before publishing
the bound marker/output/count. Source count refusal, submitted provider
failure, invalid opaque result and successor count refusal each settle
the actual attempt without silent retries.

The independent local provider fixture binds a synthetic loopback
catalogue descriptor to the actual Responses shape, default assembly,
common strategy and FF host. The actual official-route persisted
catalogue mode is compared separately against the pinned legacy adapter;
the loopback fixture is not an official provider network test. Legacy
opaque replay semantics are not replaced by the ordinary-text admission.
The next outstanding composition is opaque candidate installation into
the native Memory/Dialogue owner, including real compact/restart replay.
No production activation.

### Standalone opaque compact installation, replay and control

The independent Native Dialogue owner now selects the opaque branch from
the committed model strategy receipt. The actual native model program
retains the provider attempt, exact carriers and explicit single
submission credit. The generated DialoguePhase consumer composes these
receipts, then installs only the finalized, detached validated replay
candidate. The common Memory owner independently recomputes its canonical
opaque candidate identity against the current READY run and exact staged
archive. Text and opaque publication share a single table/cut/metadata/
checkpoint/reconciliation implementation; the opaque seed stores the
bound replay rather than a fabricated textual summary. Native restore
and Prompt continuity reuse the existing sealed summary projection.

Actual `pal-native dialogue` fixture, with a test-only loopback assembly
and the actual Responses shape/access/strategy, now performs repeated
opaque compact across three process starts. Provider 429 and successor
count failure both return a joined/settled failed result and leave the
existing checkpoint intact; only the next explicit human compact
requests another attempt. The 429 path reuses exact source count evidence.
The fixture verifies exact old/new window replay, four unique original
daily message IDs, incompatible cross-shape switch advice without
target submission, then a real think change and its preservation after
the next compact/restart. Existing semantic installation and archive
recovery tests are retained. Opaque/semantic candidate substitution on
the same staged archive is refused before table or cut mutation.

The ordinary-text independent path now composes both compact strategies.
Explicit portable handoff to an incompatible endpoint, production
resident graph and remaining release gates are still unclosed. No live
activation, no model host/image ABI change.


### Explicit portable handoff between incompatible model endpoints

Standalone human model selection now supports a second, compact-required
confirmation permit, distinct from direct switch advice. The existing
source selected in durable settings is reobserved before any model effect.
The source performs one bounded semantic checkpoint request even when
its default compact strategy is opaque. The measured target binding and
history budget are retained as typed host preparation/seed values (host
SO 138). Shape selection and provider request construction remain in the
model SO. The exact closed L, including a restored opaque-summary-only
window, is consumed through the existing native compact transaction.
Original archived message IDs are not duplicated.

The checkpoint and its archive must reconcile before fresh target
advice. Only a current target binding and compatible measured history
can proceed to the old-source selection CAS. A submitted refusal has no
automatic retry and leaves the old checkpoint. A competing external
settings update after compact submission cannot be overwritten: the
successful durable compact survives, and selection failure is reported
separately. Actual private CLI fixtures run the source Responses and
target Completion implementations with loopback-only synthetic provider
responses; the target wire contains the portable continuity once, no
opaque source replay. Restart continues on the persisted target. This
closes the explicit ordinary-human portable handoff composition, not the
full production owner graph or release gates. No live activation.


### Persisted Identity and single cold fixed-prompt renderer

The independent ordinary-dialogue composition now accepts a strict
deployment schema v2 without a duplicate system-prompt field. It
reads the existing SQLite persona/preferences through the real
native Identity repository/projection; v1 remains a private literal
fixture. No defaults or profile writes are performed. Missing or
malformed identity refuses startup before model submission. Warm
turns preserve the L1-owned frozen system/persona and do not read
or copy the fixed bodies. Human Compact takes a detached profile
candidate and publishes its use only after the existing successful
durable receipt; failed compaction does not thaw the old prefix.
The present CLI reads profile state synchronously at cold/control
boundaries, not on the generation hot path.

Cold model advice and actual cold prompt preparation now share a
single fixed-message layout, renderer and typed author validation.
Native conformance compares canonical encoded messages, including
their local IDs for the same epoch; advice never commits a preamble.
Direct compatible model switching does not consult a broken pending
profile. A compact-required confirmation reads the prospective
profile, leaves the current source untouched, and uses its fixed
body for post-compact target reassessment. If the candidate is too
large for the target, the compact remains committed but the model
selection is refused. For ordinary text and cross-shape semantic
handoff the actual loopback requests and restart exercise the old
and new persona/prefs. Opaque provider replay continues to suppress
the plaintext preamble under its existing shape policy; provider-
visible persona refresh within the same opaque window remains a
separate behavior to verify, not a claimed success.

No new transition topology, tool surface, production activation
or host/image ABI change. The full production owner graph and
whole-release acceptance remain open.

### Opaque Compact counts the actual prospective fixed successor

Follow-up to the persisted Identity composition: the bound native opaque
program previously built its no-pending-R successor from the marker
alone. The next preamble was in the Prompt capture but discarded before
the model attempt. This meant that a changed persona could add fixed
wire items after the supposedly validated successor count.

The independent compact owner now captures two detached native inputs:
the immutable current L (with current preamble) and the prospective
fixed successor (from the same accepted Identity candidate). The
latter must contain only ordinary persistent system/developer text,
not pending R. Both pins are retained by the catalogue preparation,
seed and compact attempt (host SO 139). Replacing either pin, including
an equivalent independently sealed fixed input, is refused before
submission. Bound opaque attempts originate only from catalogue
preparation; old direct compact-effect entrypoints refuse those
attempts even before the bound program starts.

The no-pending-R successor builder splices the validated opaque marker
onto the retained prospective fixed range. The shape decides which
ordinary items are covered by the original marker, exactly as on the
next actual generation. The unchanged fixed prefix is suppressed; a
changed fixed prefix remains in the verified count wire. The existing
source/submit/successor physical receipts and failure settlement are
unchanged. Failed successor count leaves the original history and
profile selected. Tests compare the actual count input with the next
generation prefix, including across process restart with unchanged
profile data, and check changed profile on the same opaque shape.
The next separate persistence obligation is to retain the accepted
prospective preamble across a profile database edit between successful
Compact and the next cold turn/restart; the CLI currently reloads
identity at startup. No production activation or full graph acceptance.

### Compact publishes the next fixed preamble in the same durable history transaction

The fixed-successor ownership obligation above is now composed into
the actual History/Memory transaction. The native Prompt owner prepares
the prospective stable message batch for the exact next committed cut
generation, and derives its instruction baseline using the same existing
history planner's initial-source ledger. The current frozen source is
untouched. Opaque successor counting consumes the prospective batch;
semantic/handoff compaction uses the same candidate for publication.
The Memory archive-stage receipt retains that exact validated candidate
together with the run/cut/candidate/source identity. Altering a detached
receipt cannot change the retained candidate.

The native compact summary's existing prompt-context metadata carries
the next epoch id, stable message records and baseline. It is prepared
inside the original whole-record table replacement and cut transaction
and saved through the existing authenticated checkpoint. No additional
history message, new file, external DB write, or alternate schema is
introduced. Restoring the summary reconstitutes its preamble pin before
the first ordinary turn. Post-compact model advice now reads that
committed pin rather than a separate speculative body. A failed compact
or unjoined checkpoint cannot grant a new durable fixed epoch.

The independent persisted-identity entry only reads profile bodies
on genuinely cold startup or explicit compact control. A restored
warm pin is authoritative even if the pending profile row is malformed.
Temporary cold author copies are retired after successful ordinary
publication or Compact. The v1/private literal path and old checkpoints
without a pinned compact preamble remain readable; the v2 persisted
identity path supplies the new fixed candidate.

Private actual CLI fixtures alter persona/preferences after successful
compact but before the first new generation, both with valid and
malformed replacement rows. Semantic and opaque compaction and
cross-shape handoff continue with the committed previous candidate;
opaque count wire exactly matches the subsequent real generation
prefix. The native storage fixture tests wrong successor epoch refusal,
detached stage receipt modification, correct install/save/restore,
and archive contention/recovery. This closes the described independent
fixed-prefix persistence obligation. Production Bootstrap/Control/
Channel/extension integration and full release gates remain open.

### Current original-plan gate audit

The prior stage audit was recorded at host ABI 123. Current host ABI
139 and the independent executable provide substantially stronger
module/composition evidence, but do not establish the production exit
condition.

| Original stage | Current evidence / outstanding gate |
| --- | --- |
| 0 — Baseline / entry | Independent exception-disabled native executable with no libpython, authenticated restore and actual ordinary dialogue; production entry still uses Python `runtime_app` / `asyncio.run`. |
| 1 — Dual-track IR / History | Native semantic/owner separation, frozen projection, native checkpoint codec and cold history restoration, durable fixed epoch. Full production import/materialization boundary is not established. |
| 2 — LLM / model control | Independent actual catalogue, model/effort controls, portable handoff and both compact strategies, shape-owned access and count receipts. Python production bootstrap still constructs `LLMRuntime`; `NativeRouteAdmission` and legacy _admit remain reachable in the mixed runtime. |
| 3 — Prompt / Turn | Independent ordinary human dialogue uses native prompt, model, physical joins and Memory publication; production `native_host.py` still builds `NativeRoundEffects`. The complete production effect/turn graph has not been accepted. |
| 4 — Memory / configuration / identity | Independent actual authenticated save/restore, archive reconciliation, semantic/opaque compaction, durable next preamble, native configuration/identity reads. Production bootstrap still constructs Python `MemoryService`; complete production module snapshot/restoration remains open. |
| 5 — Control / Channel / extension boundary | Native components and human-control lexer/transactions exist; standalone stdin dialogue is not production Channel Hub or complete extension graph. |
| 6 — Formal composition / cleanup | Production entry, plugin and other resident compositions still need their own acceptance; mixed migration paths still exist. No release gate or deployment claim. |

Focused verification and private local fixtures must not be read as
whole-production parity. Keep the original plan as the authoritative
exit condition.

### Persistent native local ingress and receipt loop

The independent human dialogue entry no longer blocks on stdio input
between model/storage receipts or waits for the entire loop to become
idle for each receipt. One resident-affine libuv loop observes the
bounded ordinary human input mailbox and each actual outstanding
native receipt. During model I/O, the input callback may append bytes
but cannot invoke the business owner. The consumer preserves one
complete line/one ordinary turn or explicit human control in FIFO
order; the existing generated business lifecycle remains the only
mutation authority.

The input owner uses a generated DialogueIngressPhase, a bounded
byte buffer (1 MiB line limit plus 8 KiB of read headroom), and explicit
full-buffer pause/resume. Pipe/TTY ingress retains original descriptor
flags and physically closes its poll handle. Regular files use one
libuv FS callback at a time; early exit joins the actual pending read
even when cancellation cannot prevent it. The business receipt watch
has its own explicit close receipt, independent of the long-lived
input handle. Complete earlier lines are retained ahead of EOF or
malformed later input. No input callback or provider output is
interpreted as a command, and there is no tool surface.

The actual loopback fixture holds the first model response while
writing more data than the pipe can contain, observes bounded
backpressure, and confirms no second request until the first joins.
It verifies FIFO reply/control ordering and checkpoint sequence,
regular-file UTF-8 split across read boundaries and EOF without
newline, early file close, actual pseudo-TTY and status flag
restoration, malformed UTF-8/NUL and empty input. Existing ordinary
dialogue, compact and handoff paths are unchanged. This closes the
local/native readiness composition, not the production MPSC Channel
Hub, extension registration or full resident graph/activation gate.

### Native typed ordinary human session and control routes

The independent C++ host now links a separate native
`pal_native_human_session` library. The stdin adapter no longer parses
slash syntax, consults identity for model requests, performs model
selection/effort policy transactions or constructs ordinary turns.
Those operations have moved to the human session, which takes an
explicit trusted human-line value and returns typed outcome/receipt
variants. No channel metadata or NDJSON enters its control authority.
The presentation adapter renders the existing observable CLI events.

The five manual built-in commands share the existing Control RouteRegistry
publication contract. Exact native slot/mount identity dispatches
human controls. The session keeps only the one-use advice ticket
needed for explicit confirmation; the actual Model/Dialogue owner
still validates and commits it. Identity startup/cold candidate reads,
compaction and turn formation reuse the existing typed owners.
A generated HumanSessionPhase verifies preparation, initialization,
route publication, exclusive call and exact withdrawal. The join
interface uses only a scoped native owner borrow and the actual
physical receipts; it does not add a provider request path.

The actual non-CLI native driver consumes the same session library,
probes refused reentry and close while joining real receipts, and
verifies typed command results and setting evidence. The actual CLI
fixture exercises normalized command names, one-use and stale advice,
unknown commands, invalid effort, preserved control ordering and
literal slash-looking model output that remains an ordinary assistant
response. No additional model tool surface or plugin control path
was introduced. The production channel/extension composition and
release gates remain independently open.

## 2026-12-08 — Typed cold ordinary-session configuration

The independent composition now consumes the existing native TOML
Owner's validated dialogue configuration receipt rather than reading
its raw configuration into the CLI and independently converting the
Compact deadline in the human control session. Validation occurs
before key provisioning, native graph startup or provider submission.
An invalid Compact deadline therefore rejects startup, rather than
failing an otherwise admitted manual Compact/handoff later. The
general loader, external TOML schema and production Python path are
unchanged. This is part of the configuration/Bootstrap ownership
cutover, not completion of the production composition.

### Independent native host composition

Moved the runtime-root lock, startup configuration, deployment parsing,
identity initialization, model catalogue/settings receipts, manual route
activation and clean closure from the stdin executable into the
resident-affine HumanDialogueHost in the actual shared native session
library. A successful startup publishes an owning host and real selection
and restore receipts. A refusal preserves its stage/evidence and the
cleanup outcome. The CLI now owns local input/receipt watching and
presentation only. The existing generated owner phases remain the
lifecycle authority; no new dispatch or automatic invocation surface was
introduced.

The direct C++ fixture exercises early and late startup refusal, root
contention, rejected wrong-thread and recursive access, clean close and
reopening the same root with its durable ordinary dialogue. The
production extension/Channel composition, remaining old Python owners
and full release gate are still open.

### Explicit isolated native install artifact

Stage 0/6 artifact preparation: the independent native entry now has
a CMake aggregate bundle target and explicit NativeBootstrap component.
The rich bundle stages only the actual native executable, coherent
versioned IR/Model Host libraries and all nine production shape/
assembly/strategy images, excluding test images and Python. The
minimal diagnostic build retains its smaller inventory. No service
installation or live activation is implied. Actual ordinary CLI
fixtures run against the relocated installed binary and installed
images rather than the build-tree executable. The production
composition and complete release gates remain open.

### Actual independent legacy ordinary-dialogue oracle

The independent legacy comparison now includes the actual legacy
Python runtime and socket client, not only codec or storage fixtures.
The oracle asserts its imported source identity and the clean pinned
legacy revision 278746586f47da59a16db6e36b60e8378a3792bf.
It provisions a private synthetic loopback endpoint; the native root
receives a detached backup of the initial SQLite configuration. Both
processes receive the same fixed human messages and explicit think
change; both are closed and separately reopened. The provider responds
only with ordinary text.

The test passes: exactly three provider submissions per implementation,
identical ordered human/assistant text parts in each actual request
including the restored third request, identical visible replies and
identical durable active-endpoint/effort settings. Legacy clean
shutdown reports the actual L1 save; native clean reopen observes
checkpoint sequence 2. The legacy full runtime still supplies its fixed
tool declarations even for this selected endpoint; the independent
native ordinary-dialogue host supplies none. No tool is invoked.
This fixture explicitly does not assert identical system/context/tool
surface, total wire bytes, cross-shape selection, tool rounds or full
production graph parity. Those broader original-plan gates remain open.

### Independent legacy model-control and compact handoff comparison

Extended the actual two-process oracle to cover both compatible
same-model endpoint selection and a distinct-model handoff. The legacy
fixture follows its real panel revision/one-use confirmation protocol
(including a confirm continuation delivered on the original panel
route). The native fixture keeps one real CLI alive while reading its
SQLite state after advice and before explicit confirmation.

Both implementations retain active selection during advice. Selection
between endpoints with the same model identity requires no Compact and
makes no extra provider request. Distinct model IDs with closed history
require Compact in both, even within the same shape; after explicit
confirmation exactly one local generation runs on the source model
and the target becomes active only after the compact result is accepted.
The next two generations, including actual process restart, use the
new model, contain the same continuity summary and do not carry the
discarded source exchange. Native reports the durable compact
checkpoint at sequence 2 and restores sequence 3 after the subsequent
turn. Both implementations agree on visible text, ordered exact
authored text parts, actual model sequence and durable selection/effort.
The legacy/native full prompt and tool surface are still distinct.

### Independent cross-shape handoff oracle

The actual pinned legacy socket and native CLI comparison now covers
six cases, including handoff from OpenAI Completion to each of
Responses, Anthropic Messages and Gemini Interactions (explicit full
history mode). All endpoint URLs are private loopback. For each of the
three cross-shape cases both runtimes perform exactly four actual
generations: source dialogue, source Compact, target dialogue and
target dialogue after process restart. No budget count requests were
observed in this synthetic configuration. The native advice step
retains original persisted settings and submits nothing; the target
selection includes the durable Compact checkpoint sequence 2, and
restart restores sequence 3. The actual selected shape's wire
vocabulary is decoded only to compare exact human/assistant text parts,
the accepted continuity summary, absence of discarded source history
and selected model/effort. The legacy and native system prompts and
tool declarations are not asserted identical; no tool call occurs.
Gemini full mode uses the default assembly deliberately; its
stateful continuation assembly is not appropriate to full mode.
This completes the described ordinary cross-shape comparison, not
all stateful/opaque provider strategies or full production graph parity.

### Native complete-module checkpoint storage admission

The native MemoryCheckpoint storage owner now accepts the complete
manifest with exactly one current schema-6 Memory declaration. The
C++ storage receiver constructs the Memory payload and takes the
enclosing graph's other explicit, detached module contributions by
value. A missing, extra, duplicate, wrong-current-schema, empty or
Memory-override contribution returns a typed manifest refusal with
the responsible module before any FF operation is submitted. The
actual journal validates the packed objects and aggregate bounds and
commits one complete shell with the native history delta. Neither
restore nor save infers non-Memory domain authority from opaque bytes.

The actual private multi-module driver uses two distinct passive
module payloads in addition to the native Memory graph. It verifies
full save, order-independent no-op, a changed non-Memory payload with
unchanged history, malformed-object failure and observation fencing,
authenticated restore retaining both payloads and subsequent combined
history/module mutation. Missing contributions after restore cannot
silently reuse the old shell; the exact descriptor set is required.
The independent ordinary human host still uses its Memory-only
descriptor, and production cross-module capture/install and result
retention remain separate open integration gates.

### Native passive Checklist state and checkpoint contribution

Added an actual exception-disabled Checklist value owner with typed
statuses, existing Unicode/count/duplicate validation, detached
snapshots and move-only prepared restore. Its schema-1 contribution
matches the existing passive plugin checkpoint payload. The real
multi-module checkpoint driver now captures the actual native
Checklist owner, authenticates/decodes the recovered shell,
prepares and installs the checklist, then mutates it alongside
native history and another passive module in the next durable
transaction. The independent pinned legacy oracle compares the
rendered snapshots and terminal/restore behavior. No tool capability,
execution routing or authorization was changed. Production Checklist
plugin selection/Portal facade and the complete cross-module
coordinator still require separate integration.

### Native passive Checklist Portal facade

The production native composition now selects a native passive
Checklist factory at Bootstrap; the existing plugin uses that factory
when mounted and retains its existing declarations/presentation.
The Python service is a DTO adapter with no mutable plan; the
runtime-state port delegates native restore preparation and consumes
a one-use owning receipt. The same native value implementation has
a resident-affine owner and an explicitly serialized Python adapter.
The latter uses shared Lease access under the owning interpreter's
GIL, matching existing passive registry conventions; no new thread,
lock or execution capability.

The actual rich Portal extension (existing isolated source overlay
excluding unrelated file-async debt) built and passed native facade
and real existing plugin registration/restore tests. Existing
portable tests and independent native owner/legacy oracle remain
green. The architecture-cycle gate still reproduces the existing
file-async import cycle on the pristine parent source. Full mixed
production composition and release acceptance remain open.

### Complete-module Compact publication barrier

Closed the remaining multi-module storage inconsistency: semantic
and opaque Compact install now share a prepared-module admission
before any table/cut publication. The existing exact archive receipt,
candidate and source guards remain. Current module identity/schema
and packed-object validation reject missing/malformed contributions
before publishing History, and the same prepared owning values move
into the subsequent native save. Existing post-publication physical
storage failure fencing is unchanged. No recovered old module value
is silently reused.

The actual multi-module driver supplies a native Checklist capture,
tests missing and non-object contribution refusals against a real
staged archive with unchanged cut/history and READY run, then
completes the checklist and installs the compact candidate together
with the exact current module values. A real encrypted join and
archive reconciliation advance sequence 4; a separate cold read
observes the compact seed, new metadata epoch and cleared Checklist.
The abstract DialogueCompactSafety model now additionally requires
prepared module evidence before installation; a deliberate mutant
without this guard is detected. Payload validity remains a runtime
obligation tested by the actual driver.

### Native dialogue mounts passive checkpoint owners

The independent DialogueOwner now composes an actual resident-affine native
Checklist owner when its declared module roster contains Checklist schema 1.
It refuses unbound non-Memory modules, a second Checklist declaration or a
wrong current Checklist schema. It does not start those incomplete owner
graphs. A recovered authenticated shell is only transport evidence: the
Checklist domain owner independently prepares and installs its detached
candidate before either Memory or Checklist is published. Authenticated
absence prepares a fresh owner instead. Restore failures preserve typed
module evidence; ingress stays fenced during archive reconciliation.

Both ordinary closure and semantic/opaque Compact now capture actual current
module state on the resident lane and move the complete contributions to the
native journal. No recovered opaque module payload is recycled. Checklist state
is not added to the model request or used to initiate operations. The Python
plugin adapter is unchanged by this independent composition. The executable's
existing HumanDialogueHost deployment still selects the Memory-only roster;
production module mounting and the complete extension graph remain open.

Exception-disabled independent source-overlay build succeeded. Real private
DialogueOwner ordinary turn, semantic Compact, archive obstruction, failed
restart, debt reconciliation and resumed turn preserve a nonempty Checklist
from authenticated sequence 1 through sequence 4; the provider sees none of
that local state. Cold owner tests check authenticated absence, unbound module
and authenticated but domain-invalid Checklist rejection. The existing
RestoreArchiveSafety model now requires complete domain preparation before
direct Ready or archive reconciliation. Both missing-guard mutants fail as
expected. Verification: 30 dialogue/legacy oracle pytest, 10 focused CTest,
18 safe TLC models and 49 expected counterexamples. Native multi-module
dialogue lifecycle Memcheck: zero definite, indirect or possible loss,
zero memory errors, 3,532 bytes still reachable in loader/library allocations.
No production service was activated.

### Native Bootstrap declares the passive module roster

The actual HumanDialogueHost startup accepts the strict new v3 deployment
schema with a mandatory explicit `modules` roster. It binds the known
current Memory/Checklist native descriptors before starting any dialogue
owner or provider operation. Configuration names modules, not schema
versions, restore order, callbacks, or code. Earlier v1/v2 deployments
remain Memory-only; they cannot silently discard Checklist checkpoint
state. The v3 declaration also explicitly selects the existing authenticated
Checklist-addition upgrade when the old manifest had only Memory. The next
durable ordinary checkpoint rebases to the exact new manifest.

Actual standalone CLI acceptance covers a fresh graph, authenticated
nonempty Checklist restore and Memory-only upgrade. In all three cases:
ordinary turn, manual Compact, close, restart and resumed turn run against
the same encrypted journal. A separate native reader verifies the stored
schema-1 payload and current manifest (not a synthesized upgrade) after
Compact and subsequent dialogue. Different declaration order gives the same
manifest; malformed or unknown rosters fail before provider submission.
This composition is passive, adds no model tool declarations, and does not
expose the complete production extension graph.

Independent exception-disabled build with model host SONAME 139 and IR 32;
no libpython link. Native dialogue pytest 27/27, focused CTest 10/10 including
the staged bundle check. Unsuppressed Memcheck of actual CLI upgrade and
restart: both processes zero definite, indirect and possible loss, zero
errors (3,404 and 2,676 bytes still reachable respectively). No lifecycle
topology was changed; the preceding actual TLC and relation checks still
apply. Production remains on legacy pending full graph and release gates.

### Native result-reference recovery preflight and install

Closed the result-reference path-validation slice of the existing
Execution checkpoint state port. Its Python facade now passes one
detached reference batch to the actual native snapshot Ledger rather
than performing per-reference Python path checks. The selected native
restore contract is version 2 and is required at owner construction;
the old bridge cannot silently substitute the portable validator.
The portable oracle retains its existing validation.

The native restore operation itself repeats the cold path guard before
staging any ownership changes: exact canonical storage root, scoped
reference id/path and final-entry symlink rejection. This keeps the
existing missing-but-correctly-scoped recovery semantics and adds no
file-read grant. Root resolution runs only in this cold restore path;
the existing hot native History reference check is unchanged. A valid
preparation followed by an invalid path at installation does not
publish any new ledger references. There is no change to invocation,
capability, access or result delivery policy.

Actual exception-disabled standalone Ledger driver and rich Portal
extension rebuilt from the isolated source overlay (the unrelated
File-async bridge remains excluded there). Focused actual-native and
portable tests: 14 pytest passed including native contract refusal,
complete reference batch, invalid path, redirected root, install-time
symlink refusal and prior ownership retention; standalone CTest 1/1.
Jacquard relation conformance and TLC snapshot suite: 4 safe models,
12 deliberate mutants detected. Standalone Memcheck zero definite,
indirect and possible losses, zero errors; 200 bytes still reachable
from Lease checked-access registry, identical in the prior Ledger
fixture without the new restore test. Production has not been activated.
The complete Execution module graph, cross-module installation and
actual reference protection across the independent Resident checkpoint
remain separate integration work; this does not claim full cutover.

### Bind the passive module transaction outside the Turn Owner

The independent native DialogueOwner no longer knows Checklist or its
payload layout. Bootstrap binds a state-only factory plan, separate from
the live uniquely owned auxiliary graph. An unknown, duplicate or wrong
current schema fails binding. The actual existing Jacquard
SnapshotTransaction drives each auxiliary prepare, install, finish and
capture using exact module/index/ticket receipts. Prepared domain state
and installed owners remain detached until the complete graph is finished;
a failure discards the detached candidates. The concrete Checklist owner
and its move-only prepared state are used through owning type-erased
native ports, without Python objects, an executable callback or any new
tool/command surface. The generic module fault preserves module, stage,
typed manifest/transaction evidence and domain/storage detail.

The enclosing MemoryCheckpoint still owns actual native Memory
preparation, capture and the physical journal join. The auxiliary
transaction does not invent a Memory receipt; DialogueOwner publishes
the recovered Memory and auxiliary graph together behind its existing
startup fencing, and moves all current contributions into the existing
ordinary/Compact save admission. The complete production Execution
and extension graph is not mounted by this composition.

Actual exception-disabled model/IR build (Lease checking enabled),
independent dialogue executable without libpython. Focused verification:
27 native dialogue pytest, 2 pinned legacy ordinary effort/handoff
comparisons, 11 CTest including the actual SnapshotTransaction driver.
The direct passive-graph fixture also checks duplicate/schema refusal,
fresh capture and wrong-thread admission. Actual generated relation
conformance and TLC: 2 safe models and both exact-join and early-install
mutants detected. Native multi-module dialogue/Compact/restart Memcheck:
zero definite, indirect or possible loss, zero memory-access errors,
3,532 bytes still reachable as before. No production activation.

### Native closed-history reset storage transaction

Added the actual native storage operation required by explicit human
`/reset`. It refuses non-current/active/reference-bearing history and
invalid timezone or fresh module contributions before any submission.
The old native Memory graph is retained. A fresh detached Memory graph
with a new incarnation and the caller's exact prepared fresh module
values is captured into a full journal base.

One FF storage credit drives the generated ResidentResetCommit relation:
authenticate old head, reconcile prior archive debt, stage exact searchable
archive under the current layout, durably bind target incarnation, commit
the new complete checkpoint by the ordinary journal CAS, guard the new
head and join archive publication. The shared old guard is released
before layout creation/rebase; a stale predecessor cannot commit. Unknown
or unverified durable publication returns no replacement graph. A positive
save with a later archive publication failure retains the durable
replacement and the exact sequence debt, which blocks further saves and
resets until reconciliation joins. No corrupt-head override is used.

Actual private encrypted storage tests exercise missing/invalid
contributions and timezone, refused archive stage preserving the old
head and live graph, successful reset with cleared fresh Checklist
state, preserved searchable old messages, subsequent ordinary history
save, second reset with obstructed post-commit calendar publication,
exact debt reconciliation, and a cold read of the final incarnation.
A second actual writer fixture proves stale reset refusal before archive
stage and preservation of the newer authenticated head. No production
data or user runtime was reset.

Independent exception-disabled build and the rich Portal storage
receipt converter build passed (existing isolated File-async exclusions
unchanged). Focused CTest 15/15 (including journal physical fault injection
and archive outbox), pytest 21/21 across ordinary/compact/passive owners,
legacy archive/reset preparation and mapped journal receipts. Integrated
native journal verifier: 10 safe TLC models and 23 expected mutants,
including the new reset topology and six reset receipt mutants.
Standalone reset storage Memcheck: zero definite, indirect or possible
loss, zero errors; 1,312 bytes still reachable in dependency caches.
The native human reset confirmation, matching fresh auxiliary graph
publication, and UI failure handling still must consume this storage
contract; no release activation.

### Independent native human reset confirmation and owner publication

The actual independent HumanDialogueSession now routes `/reset` and
`/reset confirm <request_id>` through the existing native human command
registry. The offer is bound to the resident's exact current epoch and
durable sequence, valid for 60 seconds on a monotonic clock, refreshable
while current, and consumed once. Other human input invalidates it;
model output is never an input to this namespace. Authenticated fresh
absence yields an explicit already-empty receipt. The separate model
selection confirmation cannot authorize reset.

The immutable passive binding plan is retained across the resident
lifetime. Confirmed reset validates the next cold identity, prepares
the actual fresh auxiliary graph, captures its detached module values,
and calls the existing native Memory reset storage operation. The
generated DialoguePhase admits one exact FF reset receipt. Only the
positive durable successor proof publishes Memory and auxiliary owners
together. A post-commit archive failure reports the known committed
sequence and failed readiness; the host closes and a subsequent cold
startup joins the durable archive debt before admitting another turn.
No model submission is involved in the reset itself.

Actual independent CLI tests exercise wrong/repeated/cancelled
confirmation, provider text resembling a reset command, persisted
identity change at the first new epoch, cleared native Checklist,
no retired text in new requests, post-commit archive obstruction,
failed readiness, and restart/reconciliation with exact searchable
archive membership. The fresh direct owner fixture checks no-op and
foreign/cancelled/replayed offers. Independent pinned legacy reset
comparison verifies the same ordinary authored transcript after
manual reset, unchanged model/effort settings, three generation
requests, and the preserved first exchange on disk.

Independent exception-disabled build, no libpython link. Native
dialogue pytest 28/28; all seven actual pinned legacy dialogue/control
comparisons passed; focused CTest 13/13. Generated relation conformance
and TLC dialogue suite: 19 safe models, 55 expected mutants (six new
reset authorization/join/publication mutants). Actual CLI reset,
archive-failure shutdown and recovered startup under Memcheck: two
processes with zero definite/indirect/possible loss and zero memory
errors (3,404 bytes still reachable in each). This is the independent
ordinary human graph, not the full production execution/channel graph;
no live runtime reset or deployment.

### Native human envelope and scoped reply correlation

The independent host's actual entry now consumes an owning
`HumanEnvelope` and returns an owning `HumanDelivery` with the exact
adapter-issued opaque scope/request pair, including refusals. The real
stdin adapter uses this contract without changing its NDJSON output.
Protocol reply targets remain adapter-owned and only human text is
forwarded to History/Model. The existing HumanSessionPhase and physical
receipt joins are unchanged; a runtime scope change retires pending
model and reset confirmations before slash classification.

The physical host fixture checks zero identifiers, exact correlation
on success/refusal and foreign/reentrant entry, and cross-scope reset
confirmation rejection without deleting the first exchange. The human
session fixture checks cross-scope model confirmation rejection and
successful same-scope selection. Exception-disabled independent build
passed, focused pytest 5/5 (human session/host, CLI, mailbox and reset);
actual host fixture Memcheck reports zero definite/indirect/possible
loss and zero errors, 2,548 bytes still reachable. No new state-machine
topology was introduced. This establishes the typed channel boundary
for the independent human graph, not full socket/channel migration.
No production deployment.

### Actual private Unix socket channel on the independent native host

The new `dialogue-socket` entry accepts the existing local TTY's
length-prefixed MessagePack user-message protocol on the independent
exception-disabled executable. The listener and up to eight bounded
peer ingress buffers share the actual receipt-driven libuv loop, with
per-peer ordering and fair selection at operation boundaries. Channel
normalization, opaque scope/request correlation, and presentation stay
outside the dialogue business owner. Native ordinary/model/effort/reset
operations use the same typed HumanReply as stdin. Socket replies are
request-scoped terminal frames and never become new human input.

Actual Python TTY SocketSession integration against the real native
process and local fixture provider exercised overlapping human ingress,
identical external request IDs on two connections, cross-scope model
and reset confirmation refusal, successful same-scope model switch,
unsupported attachments, oversized frame refusal without stopping other
peers, more than one buffered readiness batch, stripped session metadata,
disconnect during a submitted generation with explicit delivery failure
and preserved history, delayed reading of a 512 KiB response, SIGTERM
at an operation boundary, and refusal to replace an existing socket path.

Independent exception-disabled build passed with no libpython link.
Focused native CLI/session/host pytest 21/21. Actual socket lifecycle
under Memcheck: zero definite, indirect or possible loss and zero memory
errors; 2,676 bytes still reachable. Existing generated ingress-relation
conformance and the new LocalHumanSocketSafety model pass; wrong-route,
reused-scope and unjoined-close mutants produce expected counterexamples.
The socket listener and peers physically join before owner teardown.
This implements private ordinary local channel admission and receipts,
not the full production Channel Hub, global mailbox/outbox, streaming
presentation, plugin/interaction graph, or production release.

### Shared repository guidance in the actual native Prompt Owner

The previously landed core and software-family static repository
guidance now has a single packaged source shared by Python and native
builds. CMake embeds that resource into the exception-disabled prompt
owner. The actual identity-backed HumanDialogueSession composes the
built-in fixed developer contribution through the existing epoch
owner for cold admission, cold switch advice and prospective Compact
or cross-model handoff; reset's next cold epoch uses the same plan.
This does not change explicit fixture preambles or grant capabilities.

A typed fixed-epoch contribution lifetime keeps the rule out of the
dynamic source ledger, so an old authenticated warm L is not rewritten,
withdrawn or supplemented merely because the built-in author changed.
Native direct tests check developer placement, empty dynamic baseline,
warm absence and invalid fixed-author shape. An actual private CLI
upgrade first commits a preamble without the rule, restores that
preamble under persisted identity, verifies exact first-message
equality and absence during the warm turn and Compact request, then
observes one instance of the canonical text in the new epoch. The
existing profile, passive module and reset fixtures check one instance
in every configured request. Existing refreshable developer
contributions retain their original update semantics.

Independent native build and focused Python/native prompt/profile
regressions: 15/15; all seven pinned legacy dialogue/control oracle
comparisons passed. The actual two-process guidance-upgrade lifecycle
under Memcheck reports zero definite, indirect or possible losses and
zero memory errors (2,548 and 3,532 bytes still reachable). No generated
lifecycle relation changes. The broader contract mypy run currently
reports three errors in two unchanged execution facade files
(`native_logical_state.py:184`, `native_file_registry.py:163,175`);
it is not a passing aggregate gate. This is fixed author placement in
the independent human graph, not proof of complete production
dynamic-source roster compatibility. No release or runtime change.

### Native persisted image declaration is the cold binding authority

The actual independent bootstrap accepts `pal.native.dialogue.v4`.
Its deployment specifies trusted artifact identities/absolute paths/
revisions, the passive module roster and an explicit common transport
policy. Enabled DB endpoint rows select their own logical
`native_model` assembly and common strategy. The Model lane resolves
them through that registry within the existing persisted catalogue
preparation, then calls the actual selected SO's strict descriptor
admission. No provider-name inference, default assembly fallback,
DB-derived executable path, or second DB read/selection transaction
is introduced. The previous explicit deployment mode remains available
for older undeclared rows and differing endpoint transport policies.
The two policy modes are explicit and mutually exclusive. Opening a
v4 deployment never writes declarations or creates replay contracts.

The owning HostEndpointPolicyQuery gains a typed optional declared
transport and Host SO ABI 140. Shape/assembly/strategy image ABI and
catalogue publication topology are unchanged. Actual Model Host
inventory tests populate explicitly declared fixture rows across all
four shapes and compare the entire returned policy receipts, including
exact replay/configuration/declaration digests, with the manual mode.
The actual catalogue publication/refusal/stale-generation checks run
in declared mode too. Missing declaration, ambiguous mode, malformed
transport, unregistered assembly and wrong image are explicit failures
with no partial inventory. Private CLI validation restores a real
warm checkpoint from the equivalent explicit mode, proves unchanged
first-message bytes, then switches model, changes effort and generates
through the new deployment without Python.

Exception-disabled independent ABI 140 build and linked rich Portal
extension build passed (the existing isolated File-async exclusions
are unchanged). Endpoint declaration/policy and all independent
ordinary dialogue tests 34/34; rich actual model Portal
generation/submission test 1/1; bootstrap config/checkpoint/relocated
bundle CTest 3/3. The five actual CLI refusal/startup/restart processes
under Memcheck report zero definite, indirect or possible losses and
zero memory errors (200–2,676 bytes still reachable). No new state
machine or production activation. This removes duplicate model-image
selection from a declared native deployment, not the remaining full
production plugin/Turn/Channel/Bunshin composition.

### Actual native human model catalogue refresh

The independent owning host retains the trusted model deployment source
and its original identity/passive-owner composition. Its native command
registry routes `/model refresh` to a typed FF ModelControl operation;
the model never receives this control namespace. The source accepts
the same bounded regular deployment file (nonregular replacements are
refused without waiting), and cannot change the resident's module
roster or identity source. Newly declared endpoint/SO identities are
resolved through the actual model catalogue compiler.

Host SO ABI 141 adds the owning refresh query and receipt. Before
publication the Model lane verifies the observed active selection and
effective effort against durable settings without writing/repairing
them; the candidate must retain that endpoint and the same effort.
The existing catalogue preparation checks replay compatibility for
all retained IDs and owns transport/keepalive retirement and generation
publication. The final selection guard joins the exact result; a
prepublication refusal retains the previous generation, while a
postpublication settings failure retains the actual new-generation
evidence but marks the host not ready. The session advances its pin
only from the joined receipt. No frozen History mutation or LLM
generation is part of the refresh.

Actual long-lived private CLI/loopback fixture exercises model output
looking like a slash command, failed admission of a DB endpoint before
its shape/assembly are registered, successful addition of the actual
Messages/DeepSeek image declaration without process restart, stale
confirmation refusal, active removal and incompatible same-ID replay
contract refusal with old generation preserved, roster/FIFO refusal,
continued ordinary dialogue, explicit compatible selection and effort
change, second refresh, byte-identical old preamble, and a durable
out-of-band selection edit causing failed readiness without a
publication or another generation. The new endpoint's actual policy
descriptor is admitted; this fixture does not generate through that
new cross-shape endpoint. The postpublication external-settings race
is covered by the abstract model and guard, not a separately injected
physical race.

Independent exception-disabled ABI 141 build, no libpython link.
Endpoint declaration/policy and independent dialogue tests 35/35;
final focused refresh/declared/host/socket tests 4/4. Actual rich
Portal model and strategy-image hot-refresh regressions 3/3,
bootstrap/config/checkpoint/relocated bundle CTest 3/3 (existing
File-async overlay exclusions unchanged). Real refresh lifecycle
under Memcheck: zero definite, indirect or possible loss and zero
memory errors, 2,676 bytes still reachable. Existing generated
DialoguePhase relation conformance checked; new
DialogueCatalogueRefreshSafety passes with five expected mutants
for missing admission, active/effort preservation, stale pin and
unchecked readiness. No production deployment or full-graph claim.

### Native local channel outbox admission and independent physical delivery

The actual local TTY adapter no longer joins writable socket/timer
events synchronously inside reply admission. Each live scope owns
one bounded serialized terminal batch and independent libuv poll/
timer handles on the existing loop. A value-only
LocalDeliveryAdmission transfers the exact reply route into that
outbox. LocalDeliveryReceipt reports physical completion or refusal
later, with written/total bytes and system/cleanup outcomes. Only the
batch's own scope is eligible for delivery. A busy peer's bounded
ingress can receive bytes but cannot admit another operation until
its accepted output is settled; other peers continue at the existing
ordinary human operation boundaries. Callbacks never invoke business
owners. Normal stop drains accepted batches within their physical
deadlines before closing/joining all handles. No automatic generation
resend, reply redirection or application-level ACK/recovery is added.

LocalHumanSocketSafety now models business admission separately from
multiple disjoint peer outboxes and exact physical receipt joins.
The new SocketOutboxPhase is generated by Jacquard and
SocketOutboxSafety checks one-batch admission, bounded byte progress,
exact completion, no partial-success and normal close after all
receipts and physical handles join.

The actual TTY/private resident test pauses all reads on a peer with
a 512 KiB reply while another peer obtains a control response, then
resumes during SIGTERM drainage and receives the complete original
terminal batch. A separate actual fixture leaves the slow peer
paused until timeout, verifies its partial-write physical failure
(receipt explicitly accepted, written less than total), continues the
other peer, and closes without resubmitting the committed generation.
Disconnect-after-submission still preserves history and reports
the accepted physical delivery failure.

Exception-disabled independent build; focused channel/host/control
pytest 6/6. Both actual socket processes under Memcheck: zero
definite, indirect or possible loss and zero memory errors (2,676
and 2,548 bytes still reachable). Integrated generated-relation/
TLC dialogue verifier passed 23 safe models and 68 expected mutants,
including new output-scope overlap, partial success, lost receipt,
premature logical close and physical join mutants. This is the
native local reply-outbox owner, not the complete production
provider/plugin graph or durable reconnect delivery. No release or
runtime activation.

### Scoped streaming presentation for the independent native human socket

Host ABI 142 exposes the persisted endpoint streaming capability through
the typed catalogue binding receipt; the image ABI and IR version are
unchanged. The actual private TTY adapter chooses streaming only when
supported. Its FF receipt joiner forwards parsed text deltas while the
model runs, with one bounded preview wave on the exact human reply route.
Admission and physical receipt remain distinct. At the first unavailable
preview slice, the adapter stops previewing for that turn and checks the
accepted prefix against the canonical terminal text. The durable terminal
then supplies only the missing suffix. It may seal an in-flight preview
wave once, without changing the existing write cursor or deadline.
Preview failure is not generation failure; model failure after preview
cannot produce a successful terminal; delivery failure never resubmits.

Focused exception-disabled, checked-Lease dialogue, endpoint-policy and
declaration regressions: 38/38. The actual local TTY fixtures require a
preview before allowing the synthetic provider to terminate, verify complete
text equality, malformed-stream failure and subsequent recovery, slow-peer
isolation, nonstreaming timeout and timeout after a sealed preview. All
four socket fixtures pass under Memcheck: zero definite, indirect or
possible losses, zero memory errors (2,548–2,676 bytes still reachable).
Bootstrap config/checkpoint/bundle CTest: 3/3. Rich Portal consumer rebuilt
against Host ABI 142; native model submission and strategy refresh: 3/3.
Generated relation checks
and integrated dialogue TLC: 23 safe models and 72 expected mutant
counterexamples, including retired/foreign preview routing, duplicate
terminal sealing and rewound write cursor. This is scoped presentation for
the independent human host, not full production Channel Hub, plugin graph
or release acceptance. No live provider use or runtime activation.

### Native ordinary-human round-boundary interruption

The private local human graph now accepts `/interrupt` while an
ordinary turn waits on its exact native Model receipt ticket. A distinct
authorized peer owns the control reply; the active peer's exclusive
outbox and existing reply route remain unchanged. One decoded FIFO
head per other eligible peer can be retained, without overtaking
ordinary input. The existing Native command lexer recognizes the
manual interrupt; idle handling uses the built-in control registry.
No model response can enter this entrypoint.

Libuv receipt callbacks now report readiness and join the watch only;
the owner consumes the exact receipt and the manual stop request on
the resident lane outside callbacks. A successful stop admission
is not a completed turn. The existing DialogueOwner safe boundary
settles the actual stream and durable interrupted History closure.
A clean interrupted terminal uses the legacy socket abort frames
(`llm_error` and `llm_done`, reason `interrupted`); actual model/cleanup/
persistence failures retain their failure evidence. No preview suffix,
success reply or automatic resubmission is fabricated.

The actual three-peer TTY fixture holds the synthetic provider open
after a real preview, admits the control before releasing the
provider terminal, checks FIFO against a queued control, exact
interruption frames, absence of the discarded suffix from the next
request, and successful continued dialogue. Final checked-Lease,
exception-disabled build and dialogue/endpoint/declaration regressions:
39/39. The final interruption socket process under Memcheck reports
zero definite, indirect or possible losses and zero memory errors
(2,548 bytes still reachable). All five socket fixtures passed a
Memcheck run before the terminal presentation parity adjustment;
the modified interruption fixture was rerun on the final artifact.
Integrated generated relation checks and TLC: 23 safe models,
74 expected mutants, including exact interrupt target and independent
scope. Same-connection input remains serialized, and no Compact or
generic plugin cancellation is added. No production activation or
claim of complete Turn/Channel/Control migration.

### Actual ordinary-dialogue end-to-end performance evidence

Measured the current independent native host at `9bd0d512` (Host ABI
142, IR 32) versus the pinned independent Python resident
`278746586f47da59a16db6e36b60e8378a3792bf` on this machine's
Ryzen 5 7640HS, Debian Linux x86-64. Native build is Release
`-O3 -DNDEBUG`, Lease checking ON, exception-disabled; no LTO or
`-march=native` claimed. Each of two fresh-process, order-reversed
trials sends 104 ordinary human questions through the real local
Unix socket protocol. The same synthetic HTTP/1.1 loopback provider
returns text-only nonstreaming completions without model compute,
tool calls, real credentials or external network. Every request's human
semantic transcript matches the other implementation and the
explicit expected history. Native closes a durable checkpoint before
each terminal; its final authenticated sequence is 104. The legacy
ordinary runtime closes with its actual `l1_saved` receipt.
Native process maps contain no libpython at initial readiness or after
the final generation. Reports contain individual timings, memory
snapshots, exact request body sizes and executable/host/IR/image
SHA-256 values.

Time is wall-clock from TTY send to terminal frame; four initial turns
excluded from percentiles (100 warm samples per implementation,
nearest-rank p95/p99). Memory is the measured resident process Linux
`smaps_rollup` RSS/PSS, sampled after each turn, not the sum of child
process memory. Legacy is the real full Python resident with its small
in-process oracle TTY client. Native's TTY test client is external.
The legacy full tool/identity prompt is intentionally not removed to
make it look like a minimal runtime. First/last HTTP body sizes are
60,621/75,659 bytes for legacy and 1,686/16,724 for the independent
native ordinary graph; this is a concrete difference in scope, not
identical complete graph wire equality.

| Trial / implementation | p50 ms | p95 ms | p99 ms | Warm median RSS MiB | Warm median PSS MiB | Peak VmHWM MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Legacy first / Python | 218.174 | 409.759 | 481.105 | 214.01 | 191.64 | 219.21 |
| Legacy first / Native | 1.148 | 1.996 | 2.441 | 27.13 | 15.88 | 29.41 |
| Native first / Python | 221.137 | 414.620 | 472.670 | 214.22 | 191.81 | 219.20 |
| Native first / Native | 1.167 | 2.061 | 2.285 | 27.06 | 15.88 | 29.33 |

The ordinary-dialogue local p50 ratio is about 190x for these trials;
warm RSS is about 87% lower and PSS about 92% lower. These are **not**
full-production speedup claims or model inference measurements.
Different prompt surfaces, modules, execution graph and durability
schedule matter. The initial exploratory run had a roughly 40 ms
HTTP fixture delayed-ACK/Nagle floor (native p50 43.35 ms); the final
two trials apply TCP_NODELAY to the synthetic server only, not a
change to Pal's transport. No measured allocation, I-cache or
complete production process-tree result is inferred from this test.

Reproduction (from the native development checkout, using the actual
built artifacts and independent clean legacy source):

```sh
b="$PWD/build/native-cutover-bootstrap-recovery"
export PYTHONPATH="$PWD/src:$PWD"
export PAL_NATIVE_MODEL_BUILD="$b"
export PAL_NATIVE_IR_DRIVER="$b/native_ir_noexcept_driver"
export PAL_NATIVE_CATALOGUE_LEGACY_ROOT="$PWD/build/native-cutover-legacy-27874658"
export PAL_NATIVE_DIALOGUE_BENCHMARK=1
for order in legacy-first native-first; do
  PAL_NATIVE_DIALOGUE_BENCHMARK_ORDER="$order" \
  PAL_NATIVE_DIALOGUE_BENCHMARK_REPORT="$b/ordinary-benchmark-final-$order.json" \
  .venv-native/bin/python -m pytest -q -s \
    tests/isolated_demo/developer/test_native_dialogue_legacy_oracle.py -k 'benchmark and not benchmark-common-bundle'
done
```

Both explicitly selected Linux benchmark cases passed; all seven existing
independent legacy/control comparisons also passed (63.10 s). Raw reports
are in the specified ignored build directory. The measurement is an
ordinary human-path contribution to the original performance gate,
not full completion. The current production bootstrap still constructs
`LLMRuntime` and `MemoryService` in `src/pal/bootstrap/service.py`,
`NativeRoundEffects` in `src/pal/core/native_host.py`, and keeps
`NativeRouteAdmission` in its mixed LLM path. No production code,
runtime configuration, credentials, or installed process changed.

### Four shape images through actual native human streaming and recovery

Added a private actual-native TTY acceptance fixture for all four
shape images, not just the completion path. Each independently
mounted endpoint has a persisted streaming capability and the
same existing pure-text protocol fixture used by the lower
Model service tests. A synthetic local HTTP server withholds
the rest of the response until the TTY receives the first actual
preview. Subsequent legal liveness/progress frames cover SSE
comments, Responses keepalive, Anthropic ping and Gemini status
updates; they never become assistant text. Multiple text blocks
and Unicode suffixes must reconstruct the exact canonical reply.

For each shape, the second stream fails after previewing a real
assistant delta. The native terminal must report submitted extent,
failure and durable interrupted/failed record, not successful
completion. The third request verifies that the committed first
answer is replayed and the failed preview is absent. The process
then closes and reopens the authenticated checkpoint; the fourth
request must retain the committed history and reach sequence 4.
Exactly four provider submissions per shape are made, with no
automatic resend, tool surface or tool invocation.

Actual exception-disabled checked-Lease Host ABI 142, IR 32:
four new resident integration cases passed; 401 pinned SDK,
independent wire and actual-image corpus cases passed, and all
five native Shape CTests passed. The final four resident cases
also passed under Valgrind across eight actual Native process
lifecycles with zero definite, indirect or possible loss and zero
memory errors (2,676 bytes still reachable in each process). The
actual model-registry/shape/stream generated-relation checker also
passed 84 safe TLC models and 261 expected mutant counterexamples
(including Responses item, Anthropic block and Gemini step safety).
No business code or state topology was changed.
This verifies the previously missing all-shape streaming
presentation/recovery boundary, not a complete production
plugin/Channel graph or live-provider acceptance.

### Actual legacy disk handoff and truthful restore admission

The original cold-recovery gate must not be inferred from separate
legacy/native restarts. Added an actual legacy-generated checkpoint
handoff fixture using the pinned independent Python resident. It
performs three ordinary text generations with a real effort change
and closes/reopens the old host. The durable old-format sequence is
12 in the observed fixture. Its authenticated module inventory is
Memory v6, Checklist v1 and Execution v2, even without a single
tool call.

The fixture copies the private old recovery data and deployment key,
not the live user's root. The Native journal refuses the old-format
file before explicit migration. The existing offline import tool
creates the mapped journal with the exact same sequence and complete
snapshot; the original encrypted file remains byte-identical, and
the portable reader confirms full snapshot equality. The real
Native read-only command authenticates the new mapped head. With
the independently declared complete module roster it prepares the
actual native Memory/History candidate; it does not publish other
owners or certify their payloads.

A narrower Memory/Checklist deployment refuses the old checkpoint
at restore. Declaring Execution in the existing ordinary-human
deployment refuses at deployment because its owner is not mounted.
Neither refusal sends a new provider request or changes the
authenticated recovery files. It would be incorrect to drop the
Execution record or pass through an opaque shell as a purported
mounted owner.

The actual native startup now carries the original recovery stage,
sequence and typed manifest admission receipt into its error
presentation. In the legacy handoff it reports
`recovery_stage=manifest`, `manifest_code=3` (module set),
`extra_modules=["execution"]`, not the previous generic recovery code.
Journal, metadata, history and cut outcome codes remain visible;
raw checkpoint contents, history diagnostics, key and credentials
are not printed. The read-only diagnostic shares the same stage
spelling. No new state topology or Model/IR ABI change.

Final independent checked-Lease, exception-disabled build; 43
dialogue/shape/endpoint regressions, 68 journal/checkpoint/manifest
rich-Portal regressions and 4 native CTests passed. The actual legacy
handoff/refusal fixture passed on the final artifact under Memcheck:
both native startup refusal processes have zero definite/indirect/
possible loss and zero memory errors (528 and 200 bytes reachable).
A first exploratory fixture used an overly long Unix socket path;
it failed as expected, its own orphaned private sidecars were stopped,
and the short-path fixture passed. No installed runtime was touched.

This is concrete evidence of the remaining original-plan gate:
format conversion and detached Memory recovery succeed, but full
Execution snapshot ownership and the enclosing production graph
are not present in the independent native entry. The existing
ordinary-dialogue performance and shape acceptance must not be
substituted for a successful old-root production handoff.

### Native read-only human status control

The ordinary human host now exposes the built-in `/status` command
through its Native command registry. DialogueOwner returns a detached
read-only phase/activity and active ordinary-turn count, with observed
selection and effort from the existing valid settings receipts. No
second settings authority, provider call, transition or history
materialization is introduced. Invalidated settings evidence is
unavailable instead of reported as current.

During an actual outstanding ordinary/maintenance receipt a separate
private human peer can obtain status on the existing independent
manual reply route (only explicitly recognized status and the existing
interrupt). The status branch cannot call stop or suppress preview.
The adapter reports the count of complete valid ordinary input frames
currently buffered, including deferred decoded heads, not a fabricated
global mailbox count. Stdin reports queue count unobserved. Full
resident usage accounting is explicitly unavailable in this composition,
not zero. Existing per-scope idle confirmation retirement is unchanged.

Actual socket fixture holds the first provider response and queues a
second ordinary message, receives status with one active turn and one
buffered message before releasing the provider, then receives both
original replies. It verifies idle state, selection/effort change
receipts and zero extra provider requests from status. Stdin also
verifies status and its unobserved queue. Final checked-Lease,
exception-disabled build and focused dialogue/shape/endpoint
regressions: 43/43. Both actual status-bearing processes pass Memcheck
with zero definite/indirect/possible loss and zero memory errors
(2,676 and 2,548 reachable bytes). Existing generated lifecycle
relation checker passed 23 safe models and 74 expected mutants.
The route topology is unchanged; the read-only branch and exact
buffered counts are runtime integration evidence, not a new TLA
proof of business payloads. This does not establish full production
status providers, usage ledger or plugin/Execution composition.
No production activation or new remote operation capability.

### Ordinary native usage receipt

The independent ordinary-dialogue owner now reads an actual Model Owner
ledger snapshot at startup and receives updated snapshots from the
typed ordinary close receipt. The model lane captures the exact bound
endpoint identity and observes submission/terminal evidence while
draining the stream. Only its physical join commits ordinary usage;
the endpoint and total counters update atomically. Physical join,
logical model failure, usage accounting failure and persistence remain
separate evidence. No unproven failed provider attempt is invented.
The observed scope is `ordinary_joined_streams`: compact, keepalive,
pre-open refusals and other resident operations are excluded. The
read-only status view is not a second ledger. Host ABI 143 is required;
the endpoint shape image ABI remains unchanged.

Checked-Lease exception-disabled build: successful. Focused dialogue,
shape, endpoint and repository guidance regressions: 46/46. The
dedicated C++ ledger test also passed (success, unavailable accounting,
invalid evidence, failed request with and without proven submission).
The private socket tests assert counters before join, after two
successful streams and after a failed stream followed by a success.
Three focused dialogue cases passed with Valgrind. Generated dialogue
lifecycle verification: 23 safe models, 74 expected counterexamples.
No lifecycle topology was added or changed. This is ordinary human
dialogue accounting, not complete production resident coverage.
Rebuilt the Portal resident extension against Host ABI 143 and verified
the dynamic dependency. Three focused Model Host and native strategy
image refresh cases passed.

### Native persisted Identity read authority

The existing Native Identity Owner now supports a distinct read-only
repository binding. The independent human host uses it for persisted
cold startup and the explicit next-epoch Compact candidate. SQLite
opens read-only, prepares only read statements, and write commands
refuse before starting a transaction. The existing write-authorized
Portal identity service retains its contract. No second persona
authority or automatic refresh of the committed History epoch.

The identity-capable native bootstrap exposes `identity show
--runtime-root <dir> [--json]`. It renders the typed detached snapshot
from the same codec, preserving wide integers and nested opaque
preference JSON. Source is persisted; activation is not requested.
This is not an assertion that the legacy online configuration service
has moved or a running resident has refreshed its persona.

The independent exception-disabled executable rebuilt with no
libpython dependency. Seven direct inspection cases passed under
Valgrind with errors enabled for definite, indirect and possible loss,
including a read-only database, malformed profile, invalid UTF-8,
missing schema/database, empty identity, and an actual pinned legacy
CLI state comparison. Database bytes remain unchanged. Four focused
native prompt/profile/model-refresh lifecycle cases passed alongside
those inspection cases (11/11). The rich Portal extension was rebuilt;
the two native identity CTests and seven repository/projection pytest
cases passed. No generated state transition topology changed.
Production runtime and configuration were not accessed or activated.

### Joined human model usage, including actual Compact submissions

The independent human host now uses the same Model Owner usage ledger
for ordinary generation, explicit semantic Compact, and opaque Compact's
actual submission carrier. The bound request kind is explicit; existing
no-tool, exact catalogue, semantic-prefix, and compact credit guards
remain. Opaque accounting binds at program start but records only the
submission carrier, not describe/count/successor checks. Response shape
normalizes compact usage to typed IR at decode; original provider usage
JSON remains exclusively for legacy export. No new request or retry
is introduced. History candidate refusal does not erase an actual
successful provider outcome. Physical join and accounting receipts
remain distinct. A failed accounting receipt permanently invalidates
the human status observation for that process epoch; later successfully
recorded calls cannot make incomplete totals look complete.

The scope is now `joined_human_model_submissions`. It excludes unopened
requests, keepalive and exceptional unaccounted teardown; this is not
a claim of complete production resident usage. Host SONAME 144 and
image ABI 94 require a coherent rebuild; IR SONAME 32 is unchanged.
The checked-Lease, exception-disabled build rebuilt all four shapes
and assemblies. The original ABI 93 completion image was inspected
and retained in a private mismatch fixture: the actual ABI 94 Portal
host rejected it prior to prepare.

The initial compile exposed the explicit FF reply-slot size assertion:
the new accounting value exceeded its inline callback slot by eight
bytes. The terminal callback now owns its detached evidence through
one unique owner, preserving the inline slot bound without increasing
all slots. Measure that cold terminal allocation separately if needed.

Focused manual compact/overflow cases: 11/11. The ordinary dialogue,
four-shape streaming, independent recordings and actual shape image
corpus together passed 442/442. Four actual shape CTests and the ledger
CTest passed. The semantic and two opaque refusal/recovery fixtures
passed Memcheck across nine actual subprocesses, all with zero
definite/indirect/possible loss and zero memory errors. The exact
generated lifecycle verifier accepted 23 safe models and 74 expected
mutants; no transition topology was changed. The overflow fixture
demonstrates real failed accounting, a physically closed turn, and
continued conversation with unavailable rather than misleading status.
Actual independent legacy process comparison for the semantic handoff
and cross-shape Responses handoff passed 2/2. Rebuilt the rich Portal
consumer and matching images: 9 focused host, strategy refresh, raw
compact proposal and legacy ledger compatibility cases passed, in
addition to the real previous-image ABI refusal. No full production
activation or provider calls occurred.

### Explicit production-source cutover gate

The original-plan architecture gate is now executable independently of
the working legacy build. `scripts/check_native_resident_cutover.py`
uses scoped Python AST call-site evidence instead of counting language
files, comments, imports or the presence of standalone drivers. It
checks the public Python launch/composition seam, the actual known
business-owner construction sites and the worker composition. A moved
entry or missing probe is an inconclusive result requiring a reviewed
replacement; no-known-source-blockers is not a release certificate.
An optional explicit private binary contributes its real help command
inventory and SHA-256, not a startup or runtime activation.

Current source at the Host 144 / image 94 development baseline:
**21 known call sites**, including the Python CLI launch, mixed profile
composition, LLMRuntime, MemoryService, ExecutionRuntime factory,
ChannelRuntime/ControlPlane/PluginHost, NativeRoundEffects and
AgentTurnRuntime, plus worker Model/Memory construction. The independent
binary advertises check-checkpoint, check-config, check-restore, dialogue,
dialogue-socket and identity, not the complete production run entry.
The actual audit exits 1 (refused). Six focused regression tests
validate real scoped calls, alias scope, missing/unreadable probes,
changed entry, and the standalone artifact/refusal distinction.
No native or legacy runtime was started or modified by the audit.

This supplements, not replaces, the actual old-root handoff refusal and
the original required production graph, plugin, independent legacy,
formal, performance and release gates. Do not read this as closure of
phases 3, 5 or 6. Legacy remains usable.

### Native preserved model-control History projection

The actual existing Portal-backed Memory facade now takes the same
preserved settled selection as the independent idle model advice,
including next-user scoped instructions that the ordinary generation
projection intentionally omits. The C++ table validates the exact
selection token and closed extent and supplies the existing compact
continuity projection as an immutable seed. The cold selection retains
the first nonempty batch and duplicate seed fact only for preserved
idle control; ordinary generation does not perform that additional
scan. Text seed placement requires the committed frozen cut; opaque
seed retains its actual replay validation. Nonstandalone/duplicate
seeds, active records and stale selections still refuse exact capture.
No cut publication or new request is introduced.

The Python boundary converts the typed seed pin and handles explicit
cold compatibility reads only. It no longer calls the Python
`standalone_request_seed` or summary presentation when the current
advertised capability is available. Missing parts of an advertised
Portal contract refuse at construction. The initial extension build
exposed a missing global export; the coherent final build and an
explicit capability-refusal regression cover both exports. Genuine
unsupported history placements and older images retain their explicit
fallback; no complete production Memory or Turn Owner migration is
claimed.

Actual final checked-Lease exception-disabled native build and rich
Portal extension built. The C++ table driver verifies stale/active
refusals, immutable seed reuse, cut guards and scoped selection;
CTest passed, Memcheck zero definite/indirect/possible loss and zero
memory errors. Fifty model-switch, native history-admission and
visibility cases and seven focused table selection/continuity cases
passed. Twelve independent native control/compact dialogue cases
passed. Existing generated TurnPublication verifier passed five safe
models and fifteen expected counterexamples; no topology changed.
The current full domain mypy gate remains red on three errors in the
unchanged native_logical_state/native_file_registry files. Boundary
tests pass 13/14; the previously recorded native_file_async/file_edit
import cycle still fails. No unrelated execution or live runtime work
was changed.

### Detached legacy anchor control projection

The previous native control projection preserved scoped instructions
and canonical frozen summaries; unfrozen/anchored legacy text
continuity still needed the compatibility reader. The existing native
History Owner now resolves the exact authored anchor or the same
first-visible durable user choice without writing anchor metadata.
An absent anchor inserts the detached standalone message after
leading instructions. The owner seals only the affected batch in a
new immutable series; unchanged batches retain their exact identities.
Malformed or ambiguous anchors, duplicate continuity and active/stale
selections remain explicit refusals. Canonical frozen seed projection
is unchanged. The derived adjustment is cached against the exact
selection and cut, retired upon settled mutation, and has no
publication or operation authority. Ordinary generation does not
perform this control-only scan. The facade consumes typed pins and
keeps the cold reader independent from later table replacement.

The actual existing Portal model-control path now compares explicit
legacy anchored history to the legacy model-switch oracle with all
Python summary and history materializers fenced; missing anchors
and leading-header insertion also have regressions. The C++ driver
checks one-batch replacement, unchanged pin identity, warm reuse and
retirement of the derived raw pin. Final checked-Lease,
exception-disabled independent build and rich Portal consumer:
52 switch/admission/visibility cases and seven focused selection
cases passed; twelve independent dialogue/compact cases passed.
The native table CTest passed and Valgrind reported zero
definite/indirect/possible loss and zero memory errors. Existing
TurnPublication TLC verification passed five safe cases and fifteen
expected counterexamples. No new state topology or model image ABI
change. This closes the specified read-only historical placement
case, not the complete production resident graph.

### History-owned first-observed conversation stamps

The actual mixed native composition now selects owned stream operations
for a sealed assistant delta, sealed terminal response, and the explicit
message converter. The native table reads the tracking flag from its
published record, selects the first timestamp (or its native UTC clock),
and attaches it to the changing draft in the same call. The existing
owner-track annotation variant preserves noncanonical historical values;
a cold-restored draft retains its authored time. No Python turn tracking
set or timestamp cache is populated in this path. Compact/whole table
publication retires missing timestamp keys within the History Owner,
without a separate Python membership request. Native bootstrap requires
the new Portal contract. Explicit raw timestamp operations and the
portable backend remain independent validation paths.

Final rich Portal image and checked-Lease, exception-disabled table
driver built. 224 related tests passed, including actual isolated
bootstrap/start/join, old/new compact and cold history restoration;
13 focused stamp/compact cases passed again after preserving the
independent legacy membership-failure test. Native CTest passed.
Memcheck: zero definite/indirect/possible loss, zero memory-access
errors; the existing 4,424 still-reachable bytes are unchanged from
the immediately preceding driver configuration. Existing generated
TurnPublication relation conformance and actual TLC: five safe cases,
15 expected counterexamples. The five-file mypy comparison against
the exact parent via shadow files retains exactly the same 57 existing
diagnostics, none added.

The two targeted real-local-HTTP composition cases still fail at the
existing `budget_writes` Python callback assertion. Re-running the
exact parent Python sources and tests from a private git archive
against the same final native image reproduces both failures at the
same assertion. This is an unresolved acceptance gate, not counted as
passing or attributed to the timestamp change. No runtime activation,
remote CI, or complete resident cutover is claimed.

### Current model/prompt owner integration oracle

The two real-local-HTTP ordinary dialogue and portable-restore cases
now follow the actual bound owners instead of waiting for obsolete
Python callbacks. The test joins the terminal response pin to the
native catalogue terminal receipt, requires successful and published
usage, and forbids the old Python budget publication on that branch.
It verifies the deferred policy envelope (no Python policy pin),
the exact native replay guard and prepared budget receipt, the
effective request's retained generation source, and the selected
history pin without materialization. It observes the native L1
prompt surface directly, requiring the cold preamble and warm
no-preamble path without a reconstructed Python PromptIR.

Both previously failing local provider cases passed in full with
all the remaining wire, history, restore and no-materialization
assertions still enabled. This updates the integration oracle to
the existing native implementation; it does not change business
behavior or prove the remaining resident graph has migrated.

### Native authoritative module-name roster

The actual mixed Bootstrap now constructs the native ModuleRoster
for MainContext. Native owns ordered membership, exact generation
tickets, duplicate claims, lookup and withdrawal. Python keeps only
the opaque ModuleHandle payload bindings behind separately issued
adapter tokens. Views are materialized from the native ordered
inventory, not a parallel Python name index. The existing serialized
Python lifecycle worker can access the adapter through an explicitly
shared Lease under the owning interpreter; the adapter lock joins
its callback binding with each receipt. The independent resident
roster is thread-affine and has no mutex. Missing conversion receipts
reconcile the exact generation or retain an explicit cleanup error.

Jacquard generates the relative vacant/self/other ownership
relation. Its actual emitted edges exactly match the independent
legacy reducer. TLC: two positive models, three expected mutants
(foreign withdrawal, duplicate overwrite, ticket reuse). Checked
standalone exception-disabled driver passed CTest and Memcheck
with zero bytes in use at exit and zero memory errors. The actual
Portal build passed 3,000 differential registry operations, receipt
failure/refusal, cross-thread adapter lifecycle and real Bootstrap
register/withdraw/replacement/shutdown. Final focused suite:
161 passed, including the two real-local-HTTP dialogue/restore
cases; mypy passed on both registry sources.

This retires the duplicate Python name-membership authority, not
the entire ModuleHandle lifecycle or PluginHost cleanup/publication
owner. Existing extension callbacks and external authorization are
unchanged. No release or live activation.

### Native authoritative root service-port roster

Root mixed Bootstrap now binds NativePortRegistry rather than the
Python PortRegistry value/contract dictionaries. Native owns
insertion-ordered service names, immutable declaration tokens,
atomic batch publication and exact expected-token withdrawals. The
Python adapter binds opaque extension values and protocol declarations
by detached token only. It retains the existing Protocol validation
and direct ServiceRef presentation cache. The exact native receipt
advances or clears that cache; missing conversion receipts are
reconciled against the actual committed binding and failures remain
visible. The serialized adapter keeps its Python binding lock only
at the existing cross-thread lifecycle boundary. The independent
resident roster has thread affinity and no lock.

The generated PortNameRelation and bounded two-name safety model
passed actual TLC, including three expected counterexamples for
foreign withdrawal, partial batch and conflicting declaration.
The standalone exception-disabled driver passed CTest and Memcheck
with zero bytes in use at exit and zero memory errors. Rich Portal
tests passed 3,000 random batch operations against the independent
legacy registry, exact stale withdrawal, declaration/atomic refusal,
lost-receipt reconciliation, cross-thread adapter work and actual
bootstrap service registration/subscription/withdrawal/shutdown.
Final related suite: 173 passed, including both real-local-HTTP
dialogue and portable-restore cases. Focused mypy passed.

This retires the duplicate Python name/contract authority in the
root context. Python extension validation, presentation bindings,
temporary/legacy contexts, underlying service implementations and
full resident lifecycle composition remain distinct migration work.
No changes to external permissions or tool invocation, no release
or live runtime activation.

### Native generation-owned module work lifetime gate

Registered native ModuleHandle instances no longer retain a Python
work-token set or gate lock. The native ModuleRoster binds each
generation's generated Open/Retired gate and active work tokens to
its exact registration ticket. Acquire/close/retire/resume use typed
receipts; the roster's own name withdrawal refuses with active work,
even if its caller omitted the prior retirement check. A stale
generation cannot acquire/resume work or close a replacement's
token. Preadmission portable candidates are fenced before adopting
the facade; active or already-live foreign-owned handle adoption
refuses and reconciles its exact name claim. A removed handle reused
as a fresh generation receives a fresh gate. The native gate owns
lifetime admission only, not the callback contents or scheduling.

Jacquard-generated relation conformance and actual TLC passed two
positive models and four expected counterexamples (busy retire,
busy unload, retired acquisition, foreign close). The checked
exception-disabled standalone roster driver passed CTest and
Memcheck with zero bytes in use at exit and zero memory errors.
The rich Portal image passed 1,250 legacy differential gate
operations, busy unload, double/stale close, candidate adoption
failure and cross-thread adapter lifetime tests; actual
Bootstrap's passive module removal refuses with a live lease
before changing its mounted state. Final focused suite 180 passed,
including the two ordinary real-local-HTTP dialogue/restore cases.
Mypy passed for all three changed lifecycle facade sources.

This completes the native registered-generation work-accounting
boundary, not callback orchestration, other plugin lifecycle
publication/cleanup or the complete resident composition. External
authorization, tool behavior, and live runtime remain unchanged.

### Native administrative module-publication owner

The actual native root composition now uses NativeModulePublications.
C++ owns the ordered committed publication/observer inventories,
exact handle/admission identities, pending compensation steps, and
the in-flight transaction. It issues detached callback plans with
exact batch/step identities and validates the attempted prefix and
completed effects before settling. The language adapter retains only
the opaque bindings, runs the original synchronous observers and
reports receipts/exceptions. Native owns retry, restoration and
selective observer retirement; a failed refresh cannot replace the
committed publication, and completed compensation is not repeated
when restoration fails. Missing or malformed receipts leave explicit
ownership evidence and do not automatically repeat callbacks.
Reentrant mutation receives a busy refusal; committed read views
remain available. The old Python owner is the independent comparator.

Both generated Jacquard relations conform and actual TLC passed
four positive models and five expected mutants (stale commit,
failed commit, lost pending cleanup, repeated withdrawal and wrong
restoration-discard target). The standalone exception-disabled
driver passed CTest and Memcheck with zero bytes in use at exit
and zero memory errors. Seven existing failure/cleanup cases run
against both independent implementations, plus 500 randomized
publication/subscription/withdrawal operations with exact observable
callback order and pending-name parity. Tests also cover malformed,
stale and missing receipts, reentrant refusal and the actual
Bootstrap's failed observer replay retaining its registered owner
until compensation succeeds. Final focused suite 196 passed,
including ordinary real-local-HTTP dialogue/restore. Focused
mypy passed for both publication sources.

No callback business operation, external permission, remote worker
or tool invocation changed. The latest read-only original-plan
source gate still refuses 21 known construction/call sites and the
independent binary still exposes check-checkpoint, check-config,
check-restore, dialogue, dialogue-socket and identity rather than
the full production run entry. The native publication owner is a
real retired Python authority within mixed composition, not
completion of PluginHost, Turn Owner or the entire release goal.
No live activation or remote CI.

### Native administrative lifecycle directory and settlement

Root native Bootstrap selects NativeLifecycleDirectory, and actual
NativeCoreHost requires that directory instead of constructing the
legacy ModuleLifecycle owner. The C++ directory owns ordered owner
bindings and module mappings, snapshots the exact explicit/fallback
route, validates the ordered membership-receipt prefix, and owns
the selected ticket and detached-module status ledger. It validates
the original/normalized module identity against the native Unicode
strip contract. Only the exact selected owner and successful
administrative status can change detached membership. Python invokes
the existing administrative callbacks, retaining their opaque binding
tokens while the native operation is live. No adapter lock is held
across callbacks; replacement of a registration cannot change an
in-flight owner's receipt authority. Reentrant same-module requests
refuse busy. Callback/receipt failures are explicit and not replayed.
Capability mounting and actual plugin implementation remain their
existing contracts; no tool invocation or external permission changes.

The original-plan source audit now reports 20 known old construction/
call sites (previously 21); the ModuleLifecycle construction is
actually removed from NativeCoreHost, without altering the audit.
The independent executable and overall full-resident release gate
remain incomplete.

Final checked-Lease Portal build and independent exception-disabled
driver built. Actual TLC relation conformance and bounded model:
two positive cases and four expected counterexamples (wrong owner
selection, stale ticket, foreign receipt, failed-status mutation).
The native CTest passed, Memcheck zero bytes in use at exit and zero
memory errors. Five seeded independent legacy comparisons exercised
1,000 directory/maintenance operations, including absent bound owners
and refused membership. Additional tests cover callback-time
registration replacement without a held adapter lock, same-module
busy refusal, Unicode identity normalization, foreign/missing
receipts, and actual root native administrative detach/reattach of
a passive registered module. The final focused suite 217 passed,
including the actual native resident host fixtures, source-audit
tests and both local HTTP dialogue/restore cases. Focused mypy
passed for the three lifecycle facade/contract sources. No live
activation or remote CI.

### Native human command-panel presentation

Actual native ControlPlane now renders the human-only panel text and menu
rows through the checked Portal contract, using values from the exact
committed C++ command catalogue. Python attaches immutable presentation
fields and converts the detached receipt to channel-neutral data; it is
not the text/menu rendering authority in native mode. The projection
does not accept actions, callbacks, or model input, and has no mutable
state or lifecycle transitions. The legacy profile retains its independent
renderer. Button presentation and existing callback semantics are unchanged.

The checked exception-disabled human-control driver passed CTest and
Memcheck (zero bytes in use and zero memory errors). 120 seeded publish/
withdraw comparisons exercised exact panel text and menu payload parity,
including Unicode whitespace, Markdown literal quoting, embedded NUL,
aliases and hidden commands. A stale catalogue fails rather than displaying
the old callback payload. Actual native Bootstrap publishes and withdraws
a passive fixture command with the legacy renderer explicitly trapped.
Focused suite: 143 passed including both real-local-HTTP dialogue/restore
cases. Focused mypy's eight diagnostics match the exact parent, no new
diagnostics. No new state machine, no change to invocation or external
permission, no live activation or remote CI. This retires a presentation
slice, not the complete ControlPlane or independent release gate.

### Native L3 provider directory and selected identity

Actual Native Bootstrap now composes `NativeL3PluginRegistry` and a
`NativeL3ProviderSelector` on one C++ directory. Native owns registration
order, exact non-reused generation and payload identity, duplicate rejection,
stale withdrawal and the current selected provider ID. Its default
adoption rule is native as well. The independent resident version is
thread-affine; the existing Python adapter uses the owning interpreter's
serialized Lease and a lock solely for payload association. Python keeps
opaque provider objects by payload token and detached inventories. An absent
selected provider stays absent; withdrawal does not select an unrelated
provider, and a stale provider cannot erase its replacement. Borrowed
contexts share the original directory and selection. The old Python
registry/selector are independent comparison implementations. The null
provider also supplies its actual typed skipped batch result instead of
leaving a missing method on its declared contract.

L3 repository/catalog facts and committed generation binding still come
from the existing storage/provider APIs. Concrete L3 plugins are not moved,
no external permissions or tool invocation are changed. This is a
retirement of the registration and selected-identity boundary, not the
whole Python MemoryService or the independent production composition.

Native L3 membership reuses the Jacquard module-name relation; actual
relation conformance and TLC passed two positive models and three expected
mutants. Selection is a value replacement/default adoption, not an
additional state machine. The checked exception-disabled driver passed
CTest and Memcheck with zero bytes in use at exit and zero errors.
Five seeded independent comparisons covered 2,000 operations, including
duplicate/self/other claims, selection absence and exact ordering. Tests
also exercised lost receipts, foreign/stale generations, shared borrowed
context, existing worker adapter threads, actual SQLite catalog binding and
a private actual Native Bootstrap. Focused suite 98 passed, including
two real-local-HTTP dialogue/restore cases. The new facade passes focused
mypy; changed existing files have 84 baseline diagnostics compared with
88 on the exact parent, no new diagnostics. Core CTest registration includes
the new suite. No activation and no remote CI.

### Native L3 catalog identity and generation facts

The L3 directory contract is now version 2. The actual Memory facade
keeps a native per-service catalog identity (opaque filesystem bytes);
there is no Python path shadow in native composition. A read-only
validation does not claim that identity, the first accepted record does,
and a differing catalog refuses. Borrowed scopes preserve the independent
legacy catalog-scope behavior while sharing provider selection. A refusal
at record time after preliminary validation withdraws the exact candidate
registration, preserves the original error, and reports rollback failure
if withdrawal itself fails.

The C++ directory now also evaluates committed catalog generation/provider
facts and repository binding readiness against its own selected provider.
The storage/provider adapter obtains the real facts and performs the
existing generation binding I/O; a mismatched source generation still
avoids the active-provider read. It does not construct a duplicate
selection readiness decision. No external permission, provider implementation
or invocation changes. This is catalog identity and pure fact validation,
not migration of the SQLite catalog transaction, full Memory owner or
provider generation-effect settlement. There is no new phase topology.

Actual native CTest and Memcheck passed in the checked exception-disabled
build (zero bytes in use, zero errors). Independent differential cases
cover both catalog paths and all 32 committed / 64 readiness combinations,
and the native test exercises false validation, exact repeat, foreign
thread/version and invalid path. Actual SQLite registration, committed
generation binding, post-validation catalog conflict with exact rollback,
borrowed scope and actual Native Bootstrap all pass. Final relevant
regression suite 101 passed, including the two real-local-HTTP
dialogue/restore cases; separate portable regression 75 passed.
Focused registry mypy passed. Exact parent comparison for the four
changed existing sources: 73 diagnostics vs 74, no new diagnostics.
No live activation or remote CI.

### Native exact L3 generation binding settlement

Actual Native Memory now uses directory contract 3 and one native-selected
provider generation binding transaction instead of Python calling the
provider and assigning its selected identity. The Native begin receipt
contains an exact unique work/operation ticket, provider mount and payload
identity, requested provider/generation and captured catalog path. The
existing generated work gate protects the admitted provider until receipt
settlement. Competing directory claims and direct selection changes refuse
busy; a registration admitted just before the binding compensates its exact
candidate on a known busy refusal. A stale/replaced provider after initial
fact capture refuses without provider I/O. Actual callbacks and catalog
reads remain on the existing plugin/storage contract outside the adapter
lock. Success settlement requires the exact receipt, fresh catalog
provider/generation/path and returned repository generation; failures
and supersession abort the binding without modifying selected identity.
Lost admission receipts reconcile an exact new reservation before any
external effect; unknown settlement is reported without replaying the
provider callback. Native rejects a foreign selector at composition.

The generated L3BindingPhase topology is Idle/Binding with Begin,
Commit and Abort. Actual Jacquard relation conformance and TLC passed
two positive models and seven expected counterexamples (stale operation,
stale mount, failed callback, changed catalog, wrong repository,
busy withdrawal and wrong selection). Runtime facts and mount/work
invariants are checked by actual C++/Portal tests, not inferred from the
bounded phase abstraction. Existing legacy TLC inventory/relations check
also passed. Checked exception-disabled CTest and Memcheck passed with
zero bytes in use and zero memory errors.

Final focused suite: 111 passed, including the real SQLite provider
binding, an actual asynchronous private source-to-replacement memory swap
with preserved fact and native selected identity, a replacement during
admission, competing registration/withdrawal, external callback failure,
post-callback evidence mismatch, lost receipt tests, existing Native
Bootstrap and both local HTTP dialogue/restore cases. Focused new
facade mypy passed; 33 baseline diagnostics in the changed existing
sources exactly match the parent. The concrete catalog storage/migration
job and L3 plugin implementations are unchanged. This is the actual
generation-selection effect boundary, not completion of the whole
MemoryService or independent resident composition. No remote CI or
production activation.

### Native memory-candidate normalization and complete compact receipt

The full Native compact validator now emits one complete validated
checkpoint payload, including normalized candidates, ordered diagnostics
and retained snapshot references. It no longer returns raw candidate JSON
and separate references for Python to normalize and assemble. The
semantic checkpoint contract is version 2; Native binding refuses an
absent or older image instead of silently selecting the portable policy.
The actual Native Memory Bootstrap also injects the same C++ memory
candidate normalizer into the existing review facade, including borrowed
memory contexts. Native owns validation, field filtering, legacy
diagnostics, topic ordering/deduplication, STAR fields, and cap or uncapped
mode. The adapter only converts JSON values; it explicitly refuses
non-JSON Python values instead of silently coercing tuple/key types. The
portable normalizer remains independent. Review authorization, edits,
provider effects and durable review storage are unchanged; no new phase
topology or execution authority.

A 1,200-case randomized independent differential plus 50 fixed
value/limit cases passed exact data, order and diagnostic equality on
JSON input. Existing compact checkpoint parity includes its 300
generated wrapper/schema cases. Actual native review staging uses the
same native contract, with cap/uncapped comparison and real Bootstrap
observation. Final focused regression 94 passed, including compact
installation, control transactions, Memory Review, L3 and two local
HTTP dialogue/restore cases; final compact/review subset passed on the
last source ordering. The independent exception-disabled native
turn-table and checkpoint-owner graph CTests passed. The independent
native executable was rebuilt; three actual CLI compact/profile/passive
cases passed, including a separate compact/restart run under Memcheck.
The checked turn-table driver had zero definite, indirect or possible
loss and zero memory errors (the existing 4,424-byte reachable cache
remains). Focused new adapter mypy passed; exact parent comparison
removed two diagnostics (101 vs 103), no new diagnostics. The local
native compaction CTest registration includes the checkpoint suite.
No live activation or remote CI. This retires the candidate-data
and compact validation adapter boundary, not the whole Memory Review
owner or independent resident production composition.

### Native durable review-record storage

Actual Native Memory Bootstrap now requires and injects the native
review store factory. Review persistence uses the same
`memory_reviews` table and `BEGIN IMMEDIATE` catalog isolation,
but C++ opens SQLite, owns all statement and transaction lifetimes,
and returns typed exact transaction receipts for read/list/insert/save
and commit/rollback. The dedicated FF/libuv consumer owns the database
and scoped Lease; the existing synchronous Portal facade joins only
its exact local storage receipt with the interpreter released. The
Python review service no longer opens SQL connections or issues SQL
for its review records. Its review decisions, human authorization,
provider mutation and receipt-reconciliation callbacks remain their
existing contracts. The catalog's separate forgetting operation remains
unchanged. A transaction refusal/unknown commit retains SQLite code,
cleanup code and extent; unknown cleanup poisons the store. Lost begin
and completion receipts reconcile local transaction evidence without
replaying domain operations. Native Memory quiesce/shutdown explicitly
closes and joins an opened review store.

Jacquard-generated ReviewStorePhase relation conformance and actual TLC
passed two positive models and six expected counterexamples (stale
write/settlement, early durable mutation, abort publication, uncertain
store reuse, wrong committed value). The existing legacy TLC inventory
and generated relations check also passed. Independent checked-Lease,
exception-disabled native CTest passed; actual deferred SQLite foreign
key commit refusal rolls back and reopens the exact transaction scope.
Memcheck found zero definite, indirect or possible loss and zero memory
errors; 200 bytes are still reachable in the checked Lease registry
cache, observed with all leak kinds.

Four seeded transaction comparisons exercised 800 portable/native
transactions with identical record/order/commit/rollback observations.
Additional tests cover stale and lost receipts, read-only refusal,
independent portable/native durable handoff (Unicode path and state),
cross-instance catalog serialization, exact active close refusal and
actual Native Bootstrap's review stage with the Python catalog
connection explicitly trapped. Existing human review service tests run
against both storage implementations, including final authorization,
edit/stale button, durable recovery after provider commit and forgetting.
Final focused suite 165 passed, including compact, L3, memory swap and
both real-local-HTTP dialogue/restore cases. Focused mypy on the two new
adapter contracts passed; exact parent comparison for changed existing
files: 117 vs 120 diagnostics, no new diagnostics. New native CTest
registration includes the storage and review suite. No live activation
or remote CI. This retires the review-record persistence boundary, not
the remaining review domain owner or independent production cutover.

### Native review domain state and exact submission guard

Actual Native Memory Bootstrap now requires and injects NativeReviewStatePolicy.
The C++ detached durable-record reducer creates normalized review drafts
(using the compiled memory-candidate normalizer directly), checks normalized
channel owner facts, validates the exact revision, owns candidate decisions
and edits, clears authorization on changes, and publishes reviewing,
authorized, failed or completed state. Native owns the zero-accepted
completion revision, the provider outcome state, and the exact submission
authorization comparison. Native validates the expected accepted count and
digest spelling before authorization; the existing canonical request
serialization/digest is deliberately retained unchanged as the provider
receipt compatibility contract. The human authorization path is not
broadened; actual provider commit remains the existing external callback
after source/forgetting checks. Review storage stays on the native FF lane.
The adapter does not mutate these business state fields. Pending-batch
inventory selection, provider request projection/receipt reconciliation
and canonical byte encoding still belong to the remaining facade.

Jacquard-generated ReviewStatePhase conformance and actual TLC passed
two positive models and seven expected counterexamples (stale revision,
pending authorization, edit retaining authorization, empty completion
with accepted records, missing provider receipt, wrong submission digest
and wrong revision advancement). The bounded relation abstracts the
external hash/read facts; actual C++ guards and real provider tests
check them independently. Existing legacy TLC inventory passed.
Exception-disabled standalone CTest and Memcheck passed: zero definite,
indirect or possible losses and zero memory errors, with 200 bytes still
reachable in linked Lease registry state.

Five seeded independent portable/native state comparisons exercised
1,200 operations, including Unicode line splitting, exact revision,
failure/retry and completed receipt behavior. Owner comparisons include
missing legacy user scope and exact channel identity metadata.
The actual private Native Bootstrap stages through C++ without invoking
the old normalizer or Python catalog connection. Existing review service
tests run both native state/storage and portable implementations; a
tampered draft cannot reuse the prior authorization or submit a provider
mutation. Final relevant suite 174 passed including native L3, memory
swap, review, compact and both real-local-HTTP dialogue/restore cases.
Focused new facade/state contracts pass mypy; exact parent comparison
for changed existing sources is 82 vs 93 diagnostics, no new diagnostics.
No remote CI or live activation.

Original-plan read-only source audit rerun: still 20 known Python
construction/call sites; independent binary exposes check-checkpoint,
check-config, check-restore, dialogue, dialogue-socket and identity,
not the full production run entry. This change retires a real review
state authority within mixed composition, not the whole resident cutover.


### Native Memory review pending selection and provider request projection

The actual Memory Review state policy now requires Portal contract v2.
Native selects the first non-completed record matching the normalized
human owner identity in durable list order; the adapter returns the
selected existing record, not a duplicate review table. Native projects
accepted drafts into provider-neutral L3 commit requests, with the
authoritative source Task binding taking precedence over candidate scope,
stable batch/candidate mutation IDs, STAR fields, edited provenance and
exact source contents. Missing authoritative Bunshin Task binding remains
a refusal; malformed normalized candidate fields do not produce requests.
The original portable projection remains the independent behavioral
oracle, not a native failure fallback. Provider-facing dataclass
conversion and canonical JSON hashing remain at the language edge to
preserve existing authorization and durable provider receipt bytes.
Actual provider calls, receipt reconciliation, forgetting, source
validation and transaction coordination are unchanged.

The five seeded review sequences now also compare projected request
values throughout the 1,200 operations. Additional tests compare
canonical provider digests and cross-profile authorization, including
Unicode, small floats, signed zero and legacy source identity values.
Pending order and mismatched identities, missing source Task binding and
malformed candidate content are covered independently. The focused rich
profile suite passed **181 tests**, including both real private local-HTTP
dialogue/restore cases and real memory review provider mutations. Standalone
exception-disabled CTest and Valgrind passed (0 definite/indirect/possible
losses, 0 errors; 200 bytes still reachable in the Lease registry).
Generated relation and actual TLC rerun passed two positive models and
seven expected counterexamples; no phase topology changed. The two
changed state policy modules pass mypy. The independent portable focused
run passed 18 tests. Architecture checks passed 13/14; the existing
file_edit -> native_file_text -> native_logical_state -> native_file_async
-> file_edit import cycle fails identically in a freshly archived exact
parent checkout. This known remaining gate is not changed or waived here.
No remote CI or live activation.


### Native Memory review receipt resolution and human presentation

The actual state policy now requires Portal contract v3. It makes the
provider-receipt admission and exact original-provider identity decisions
natively. The receipt digest comparison happens before decoding references
and the existing Jacquard CompleteReceipt transition settles only the
matching draft; this never invokes provider commit again. The opaque
provider's receipt query, canonical hash encoder, source validation and
forgetting serialization stay at the existing external boundaries.
The native human review projector owns complete card content, candidate
navigation, decision counts, permitted edit fields, final review and
resolved/reply modes. The Python converter attaches the existing
revision-bound human callback envelope and channel route. No new model
tool, callback authority, or plugin access has been introduced. External
failure redaction remains in the shared diagnostic boundary; only the
public notice is passed to the projector.

The actual private Native Bootstrap uses this policy; the portable
presentation and receipt decisions serve as the detached oracle.
336 full card comparisons include exact callback arguments, Unicode,
candidate/field selection, failed diagnostics, completed and invalidated
records, and opening/update delivery. The real SQLite crash-after-commit
test now also injects a mismatching durable receipt hash, verifies the
authorized draft is unchanged and no extra provider mutation occurs, and
then restores the legitimate receipt to check recovery. Focused rich
profile regression passed **183 tests**, including both private local-HTTP
dialogue/restore cases. The three state/presentation contract modules
pass mypy. Independent exception-disabled CTest and Valgrind passed
(0 definite/indirect/possible loss, 0 errors; 200 reachable registry
bytes); generated relation conformance and actual TLC passed two
positive models and all seven expected counterexamples again. No new
state machine or phase topology. No remote CI or live activation.
Memory Review's remaining Python lifetime/transaction coordination is
not counted as a native executable cutover; the full plan remains open.


### Independent Native host adopts the existing runtime ownership fence

The previous independent executable acquired only a directory flock;
the actual portable host and all offline configuration/package CLIs
instead acquire packages/.runtime.lock. Those two locks did not exclude
one another. Native HumanDialogueHost now acquires both the compatibility
directory fence and the exact portable file lease before reading the
deployment or opening business owners. The new move-only root lease
owns both descriptors for the full host lifetime. Lock acquisition is a
synchronous nonblocking OS resource operation, not a new business state
machine. It checks the named inodes without following an unexpected
symlink or waiting on a FIFO, reports the precise refusal/errno and
cleanup evidence, and never unlinks the lock file. Release happens after
the physical control and dialogue join; a close error cannot be emitted
as a successful closed receipt. The older directory fence is retained
so preexisting independent Native executables also remain excluded.

The actual portable runtime_lease function is source-identical to the
pinned independent legacy baseline 27874658. A private cross-process
test now holds that real lease while invoking the standalone executable,
proves refusal before deployment, key and checkpoint work, then proves
reacquisition after failure. It covers the old directory lock,
symlink/FIFO refusal and stable lock inode on release. The actual
socket-host fixtures test the reverse direction: the portable lease
is refused while the Native host is ready, and becomes available after
process shutdown. The existing late-deployment startup-refusal and
restore/restart cases also exercise both locks. No runtime files or
credentials from a live runtime were touched.

Focused independent run: 10 passed (including real local socket and
human dialogue/control/restore). Native bootstrap config, checkpoint,
restore, relocated bundle and two Dialogue recovery CTests: 6 passed.
Three real private host cases under Valgrind passed; across four
instrumented processes, zero definite/indirect/possible bytes lost
and zero errors (only linked-library reachable allocations).
Separate refusal and missing-deployment FD checks show exactly the
three standard descriptors open at exit. No state relation changed;
no remote CI or live activation. This repairs a real independent
bootstrap cutover boundary, but does not turn the private human host
into the full production Native Resident or complete the overall plan.

### Independent native identity configuration through the existing CLI

The standalone socket host now owns the existing
data/control/config.sock endpoint, confined to the private user-owned
runtime root. It admits only identity.inspect and identity.refresh,
both with empty arguments. The original pinned legacy CLI identifies
the live owner using the existing runtime lease and consumes the same
length-framed MessagePack response contract. Human TTY and configuration
listeners have separate typed decoders and correlation spaces; their
byte transport, physical peer joins, outbox and Jacquard ingress
relations are reused. No generic configuration callback, tool route,
network listener or fallback was added. Existing unexpected socket
files are preserved and reported with the corresponding startup stage.

The actual native IdentitySource services both operations on the same
owner thread, including during the synchronous model receipt join, with
the join borrow scoped to that call. Inspect returns the current
projection; Refresh performs a coherent read-only repository read and
publishes only the projection. A busy operator transaction now refuses
immediately instead of sleeping five seconds on this loop. The existing
SQLite read is still local synchronous I/O; this is not a claim that
all identity storage is on an asynchronous FF lane. Captured Compact
successors and committed frozen History remain independent. The
offline lossless profile JSON writer is shared, and an unrepresentable
live MessagePack value reports that its native projection is available
rather than rounding or claiming rollback.

The first Memcheck run exposed a real dual-listener liveness defect:
physical peer-close joins can consume readiness on another listener
before the enclosing loop sleeps again. Added non-consuming frame,
listener and receipt readiness observations, and an exact joined-watch
check before the next loop run. No business state topology changed.
Repeated fresh peer requests, concurrent local human/configuration
queries, and queries overlapping the held model terminal exercise
these guards. Both listeners and their accepted outputs are joined
before the existing runtime leases are released.

The independent test now uses the exact pinned legacy identity CLI
for both live show and refresh, including refresh during a held local
provider stream. It verifies that the first two generation requests
retain Original Pal, the committed Compact successor uses Updated Pal,
wrong-protocol frames and unknown methods cannot become turns, invalid
and contended refreshes preserve the prior projection, and wider
opaque integers are never rounded. Native offline identity inspection
continues to be lossless and source-labelled. The final focused suite
passed 17 tests, including identity profile, real local socket,
shutdown/refusal and independent legacy inspection. Two identity
repository/projection CTests passed, as did the six bootstrap/dialogue
recovery/bundle CTests earlier in this slice. Final real socket
Memcheck run passed both cases with zero definite/indirect/possible
losses and zero memory-access errors (reachable linked-library state
reported). The full focused check_dialogue.py relation/TLC run passed
24 positive models and 79 expected counterexamples, including the new
IdentityConfigurationSafety and five mutants. The legacy formal
inventory check passed. No remote CI or live activation.

This is the actual independent host's first existing configuration
CLI operation family, not a Python-only accelerated slice. The other
configuration operations, complete plugin graph, native run entry and
remaining Python ownership gates are still open.


### One native control registry status projection for both compositions

The read-only RouteRegistry::status receipt now derives sorted canonical
names and the alias count from one exact committed catalogue generation.
The value contract is independent of the registry implementation and
its generated mount relation. The actual mixed Native Bootstrap uses
Portal contract v2 and no longer materializes or traverses Python
callback specs to implement the existing control.inspect operation.
The portable registry snapshot remains the independent behavioral
oracle. Native refuses a stale facade generation.

The actual independent host's existing local configuration listener now
accepts the additional closed typed control.inspect operation with no
arguments. The operation observes the same native human control registry
that backs /control; it neither invokes a callback nor advances the
dialogue or changes the published registry. The shared owner-affine
ConfigurationPort admits only identity inspect/refresh and control
inspect; no arbitrary method route is installed. The actual private
roster is returned, not the still-unmigrated production plugin roster.
The scoped join supports the read during a held model receipt. Foreign
thread and closed-host access is refused before reading owner state.

Actual pinned independent legacy CLI pal control status now consumes
the Native host's response, including during generation. Existing
identity and wrong-protocol/refusal coverage remains. The rich native
fixture traps Python callback materialization and checks exact command
and alias count before/after module withdrawal. 400 deterministic
registry publication/withdrawal comparisons match the portable snapshot.
Final rich focused regression: 141 passed (including both private local
HTTP dialogue/restore cases). Independent private host regression:
8 passed; 2 real process Memcheck cases passed with zero
definite/indirect/possible byte loss and zero access errors. Generated
registry conformance and actual focused TLC passed 8 positive models
and 9 expected counterexamples; no phase topology changed. The
changed typed route modules pass mypy. No remote CI or live activation.

Reran the original-plan source admission gate against the actual
independent binary: still 20 known old construction/call sites and
no advertised production run entry. The private host now supports
the original identity and control status CLI operations, but neither
this projection nor that integration clears the remaining full-resident
ownership and release gates.

### Independent identity repository and projection on one FF read lane

The actual independent HumanDialogueHost no longer executes SQLite
identity reads or profile projection on the resident thread. Its
IdentitySource owns a native read-only FF/libuv lane. The producer
creates, uses and destroys the SQLite repository and projection under
the existing exclusive Lease owner cell; only the closed read-operation
set (inspect, refresh, refresh-and-capture-prompt) is admitted.
The combined prompt operation captures the exact just-published
projection in one producer effect, not two independently interleavable
commands. Frozen History and the detached successor remain separate
owners. The existing Portal identity service keeps its public contract.

The lane reuses the generated ResidentJournalSlot relation and typed
async receipt transport. The consumer retains the exact ticket and
joins its wake fd through the existing scoped libuv receipt consumer.
A steady-state read never runs on the resident event-loop thread.
The scoped join does not call a second identity operation or advance
the model owner from an IO callback. The cold lane-start handshake
and physical shutdown join remain explicit lifecycle operations.
A stale/foreign ticket refuses before touching the producer. If the
event-loop watch itself fails, the lane stops and physically joins
the producer, consumes the exact completion where available and
returns transport plus observed storage evidence; it does not retry
or pretend that the already completed refresh was undone.
The host joins the lane before withdrawing its identity owner and
releasing the runtime lease.

Independent exception-disabled CTest exercises single-flight admission,
wrong ticket and wrong-thread refusal, close-before-join refusal,
cached versus refreshed profile, exact detached prompt preservation,
invalid and contended repository reads, failed-watch cleanup and
missing database without creation. Memcheck reports zero definite,
indirect or possible byte loss, zero access errors, exactly the three
standard file descriptors remaining and 200 reachable Lease-registry
bytes. Actual independent profile/compaction/reset/model-control/local
socket/identity CLI regression passed 22 tests; both active-stream
identity configuration and profile restore cases passed under Memcheck
(four instrumented process reports, zero errors/losses). Seven
bootstrap/recovery/identity CTests and two corresponding rich identity
CTests passed. The rebuilt actual mixed native image passed 37
identity/prompt/control/real-local-HTTP regressions. The reused journal
relation/TLC suite passed 10 positive models and 23 expected
counterexamples; the existing IdentityConfigurationSafety model also
passed. No new state topology, remote CI or live activation.

The independent local configuration consumer still uses the scoped
receipt-join event-loop style of the existing ordinary human host;
this change removes synchronous SQLite work from that loop, not a
claim that the entire resident's startup or all command families
are fully migrated.

### Native memory review operation ownership across provider receipt

ReviewStore ABI v2 moves the full logical operation admission from the
Python review service RLock to the existing dedicated native SQLite FF
owner. A Jacquard-generated Idle/Held/Closed operation phase governs
entry, release and shutdown independently of the existing transaction
phase. One operation retains its exclusive native ticket across the
initial durable read, the existing authorized provider callback and the
final durable update. No provider authority, approval rule or canonical
digest changed. The Python facade still calls the existing provider port
and transfers detached values; the portable implementation retains its
serialized context for comparison.

The exact operation owner and increasing transaction sequence are required
for admission/inspection. Transaction settlement retains its existing
distinct ticket. Lost enter/leave receipts reconcile only the matching
request correlation, and lost begin/commit receipts reconcile only the
matching operation and sequence. Recovery never replays the provider
callback. A competing native operation or close receives an explicit
busy refusal rather than waiting on the removed Python RLock. This is
an intentional concurrent-admission distinction from the portable path,
not a claim of byte-identical concurrent scheduling.

Rebuilt the rich actual extension and exception-disabled standalone
storage driver. Focused rich regression 184 passed, plus 2 portable/native
provider callback tests passed: a concurrent read during the existing
authorized provider callback is refused by native admission, and replay
of the completed review does not call the provider again. The noexception
standalone review CTest passed; Memcheck reported zero definite,
indirect or possible byte loss and zero access errors, three standard
file descriptors at exit and 200 still-reachable Lease registry bytes.
Generated relation conformance and actual TLC passed both operation and
transaction phase/safety models (four positive models), six existing
transaction mutants and five new operation mutants. The new bounded
operation safety model explored 132 distinct states. No live activation
or remote CI. This closes one ownership seam, not the full resident
cutover or the remaining provider facade.

### Fence incomplete offline endpoint migrations at independent startup

The independent executable previously held the legacy offline-runtime
lease but did not honor the existing endpoint ID migration recovery
marker. A partially completed offline migration could therefore reach
Native business composition. It now observes the exact existing
endpoint-id-migration.json entry relative to the held root directory
descriptor, after acquiring both leases and before even opening the
database or reading the deployment. A present marker or an inspection
failure refuses with a typed startup stage, code and OS error. The
marker is not read, followed, rewritten or removed. A dangling symlink
or FIFO also refuses immediately; the offline migration owner alone
remains responsible for settlement. This is a cold durable-configuration
guard, not a per-message or model-request compatibility gate.

The rebuilt independent exception-disabled executable passed five
local startup lease/migration regressions including the pinned legacy
CLI refusal on the same private marker. Four marker types passed
Memcheck with no definite/indirect/possible losses or memory errors.
Eight focused bootstrap/restore/identity/control/bundle CTests passed.
The refusal preserves the marker inode/content, database bytes and
absence of journal or credential files, and relinquishes the exact
legacy lease. No new state machine or change to generation, tool,
plugin, or authorization behavior. No live activation/remote CI.

### Native review provider request projection and canonical digest

ReviewState ABI v4 returns the compiled accepted provider request rows
and SHA-256 of their canonical byte representation in one typed receipt.
The actual review facade uses this batch digest for final human
authorization, provider submission verification and receipt reconciliation
instead of constructing a second Python canonical request encoding.
The independent portable policy and existing provider commit continue
using the original content_hash contract. No provider authorization,
source validation, forgetting boundary, callback or phase changed.

The native encoder reuses the existing bounded lossless JSON lexical
parser and finite-number canonical formatter; it sorts decoded UTF-8
keys, preserves integer spellings and uses the original compact JSON
string escapes. The detached provider projection remains subject to the
existing strict state decoder (which explicitly refuses out-of-domain
source integers; the new canonical encoder itself can preserve wider
integer tokens). No rounding, fallback or hash is published for refused
states. The canonical encoder is a cold value function, not a claim of
new generic shape coverage.

The actual rich extension and checked exception-disabled standalone
driver rebuilt successfully. Focused regression 194 passed, plus the
explicit out-of-domain refusal case. The suite includes more than 4,000
seeded finite binary64 values, Unicode/key order/control escaping, the
signed and unsigned 64-bit limits, portable/native authorization handoff,
and a real authorized SQLite provider callback with Python review-side
digest computation trapped. A separate pinned legacy process
(278746586f47da59a16db6e36b60e8378a3792bf) independently confirmed
100 batches containing 6,400 finite floating-point values and Unicode
fields against its original content_hash. Standalone review CTest and
Memcheck passed (zero definite/indirect/possible losses, zero errors,
three standard descriptors and 200 still-reachable Lease registry
bytes). Existing generated review relation and actual TLC passed two
positive models and seven expected counterexamples. The changed typed
modules pass mypy, and their import graph is acyclic. General architecture
checks: 13 passed, one known pre-existing file_edit/native_file_async
cycle remains outside these changes. No live activation or remote CI.

### Preserve opaque review source and provider receipt without using the wire numeric domain

The previous review digest regression exposed a real cold-state parity
gap: the legacy owner can preserve arbitrary-size integers in source
metadata, while the strict native IR DOM rejects such values. The native
review owner now separates source metadata and provider_result into
validated raw JSON member lexemes. Only the actual source policy inputs
(Task identity, source kind and normalization diagnostics) and the
other typed state fields enter the strict DOM. Raw source values
remain bound by the exact provider request digest and existing source
validation; provider receipt evidence is retained rather than interpreted
as a model request or policy. This also avoids a new failure after an
actual provider commit returns those same opaque values in its result.

The additive strict raw-object scanner uses the existing bounded grammar,
refuses duplicate keys at every depth, preserves number lexemes, and
does not alter the existing typed decoder or raw catalogue API. Its
business consumer composes validated raw values by exact decoded member
identity, not substring replacement. Typed task/revision/authorization
and result-count checks, provider callback and authorized receipt
settlement remain unchanged. Unlike the previous source-wide-integer
refusal, an opaque source integer now survives staging, editing, resume,
authorization, provider request hashing, final settlement and durable
reload; an out-of-domain typed Task identity still refuses. Provider
result data remains lossless on failure and completion. No extra state
machine, provider execution authority or model admission was introduced.

Rebuilt the actual rich extension and checked exception-disabled
standalone IR/review targets; 262 focused regressions passed (including
72 review/store cases, real provider settlement, crash-after-commit
recovery, wrong receipt rejection and no duplicate provider mutation).
Independent IR regression 85 passed. A separate pinned legacy process
confirmed 100 digest batches with 3,200 signed wide integer samples
(65–511 requested random bits) and nested Unicode values. Standalone
review CTest and Memcheck passed (zero definite/indirect/possible losses,
zero memory errors, three standard descriptors and 200 still-reachable
Lease registry bytes). Actual generated review relation/TLC rerun
passed two positive models and seven expected counterexamples.
No live activation or remote CI.

### Independent persisted endpoint inventory and settings read

The actual exception-disabled standalone executable exposes a native
`llm list` command with explicit runtime root, disabled filtering and
JSON/table presentation. The native cold inventory opens SQLite
read-only, validates required endpoint schema fields (from the existing
row .def), legacy identity constraint and complete unique provider/model
index, and reads all persisted native declarations plus the active
setting in one read transaction. The runtime settings Store and this
inspector share the exact same settings read helper. The actual
startup marker fence is also shared; the inspector checks it before
and after the snapshot without claiming the runtime's exclusive lease.
No model images, credentials or provider requests are opened.

The public projection keeps the established CLI fields, ordering and
Unicode table alignment. The existing lossless canonical encoder
preserves opaque discovery values including arbitrary-width integers.
Missing or malformed data and pending migration refuse with typed
diagnostic evidence and no partial output or DB mutation. Valid
configured inputs match the pinned independent legacy CLI (parsed JSON
and byte-exact text output). Invalid persisted schema/index, invalid
disabled declaration and pending marker also refuse on both paths.
The new cold inspector intentionally does not initialize missing
tables, and it applies the native data-only declaration contract,
not every legacy provider-policy validation or image admission. These
differences and remaining production CLI/configuration ownership are
explicit; this does not assert complete phase 2 or 4 parity.

Actual independent focused regression: 28 passed, including 12 inventory
tests and existing identity/migration/ordinary human model-refresh
fixtures. All 12 inventory tests passed under Memcheck. Nine native
bootstrap/restore/settings/control/identity CTests passed; the actual
exception-disabled settings driver under Memcheck freed all heap
blocks, with zero access errors and three standard descriptors.
The rebuilt independent executable has no CPython link. The original
source cutover gate continues to refuse: 20 known Python construction
or call sites remain, and the actual help now additionally advertises
llm (not production run). No new state topology, live activation or
remote CI.

### Independent cold endpoint removal with one durable transaction

The full native executable now implements explicit offline
`llm delete`. The CLI takes the exact existing runtime lease and
migration fence before any write. It shares the persisted schema,
native data-only declaration validation and inventory snapshot with
the read-only list command, within one SQLite BEGIN IMMEDIATE
transaction. One exact endpoint is removed, its thinking setting is
cleared, and the active setting is removed only if it names that
endpoint. There is no replacement selection, credential-file access,
model image loading or provider request. The native settings Store
and this command share the original typed commit/rollback settlement
code, including unknown extent and cleanup evidence. The connection
enforces the same foreign-key policy as the existing repository.
The human acknowledgement follows settlement, not initial admission.

Actual 12 private endpoint removal regressions pass, including three
independent pinned legacy comparisons (exact durable rows/settings,
credential sentinel bytes and human output), repeat/missing removal,
offline lease/pending marker/schema rejection, statement abort,
automatic rollback, active-setting failure, immediate foreign-key
failure and deferred constraint failure at COMMIT. Failure paths
retain the original database state and release the lease. All 12
cases pass under Memcheck. Broader focused independent regression
40 passed, including inventory, identity and model-refresh cases.
Nine native bootstrap/restore/settings/control CTests pass; the
exception-disabled settings driver frees all heap blocks under
Memcheck, zero errors, three standard descriptors. No new state
machine topology; this is a synchronous cold SQLite transaction.
The private independent host still requires an active model on
startup, unlike the desired unselected-model human control flow.
Live configuration mutation and production CLI replacement remain
unimplemented. No live activation or remote CI.

### Admit a genuinely unselected native human resident

The independent bootstrap now admits a successful captured selection
whose active endpoint is absent, including an empty enabled catalogue.
This removes the previous artificial startup refusal after explicit
offline removal of the selected model. The existing native selection
owner already represents absence; startup does not infer another model.
The ordinary human route returns a typed no_active_model refusal before
opening a turn, constructing a prompt, modifying History or invoking a
provider. The same refusal is nonfatal through the actual local socket.
Effort inspection reports absence, and invalid effort/Compact operations
retain their existing explicit refusal. Status has no invented endpoint
or effective effort.

A human catalogue refresh may now preserve exact absent selection. The
existing ABI string field represents absence by an empty identity
only after a successful settings capture, and the native model lane
compares it against both the admitted selection and durable settings.
It requires no active effort rules in this case, does not repair an
effort or select a fallback, and preserves the old generation on a
failed candidate. The existing selected-model guard remains in force.
A stale external settings writer yields a nonpublished, not-ready
receipt; no silent adoption. Explicit human selection uses the existing
advice/confirmation/CAS and generated selection-commit relation, and
warm compatible history continues without re-materialization or reset.
If a handoff requires Compact but there is no current source, no
automatic source or handoff is authorized.

Rebuilt the actual exception-disabled independent host/model library.
45 focused actual regressions pass, including three new no-selected
cases (nonempty/empty catalogue and local socket). They prove no
provider submission or history publication on refusal, successful
and failed refresh from absence, explicit confirmation, warm restore
and rejection of externally changed active settings. The three cases
run under Memcheck across seven real native processes: zero definite,
indirect or possible byte loss, zero access errors and only the three
standard descriptors remaining. Nine focused native CTests pass.
The existing HumanSessionPhase topology is unchanged. New bounded
UnselectedModelSafety (2,340 distinct states) extends that generated
relation and verifies ordinary refusal, absent selection preservation,
exact refresh comparison and explicit confirmation, with four
counterexample mutants. Final integrated dialogue checker passed 25
positive models and 83 expected mutant counterexamples, including
generated relation checks. No live activation or remote CI. Remaining
complete resident/plugin/control/configuration owners and full release
gates are not certified by this private ordinary-human composition.

### Native review submission facts and provider-owned storage boundary

Memory Review no longer reaches through a selected L3 provider to its
private SQLite connection, repository lock or tombstone catalog.
Native ReviewState ABI 5 projects the exact accepted provider rows,
legacy SHA-256 authorization digest, source verification requirement
and typed source references from a single decoded state. The original
source remains lossless, including arbitrary-width opaque numbers.
Dependency presence (including null) retains the existing mandatory
producer validation; malformed reference-list types refuse explicitly.
The Python facade consumes the typed batch and invokes the selected
provider's explicit L3ReviewProviderPort. There is no unguarded
commit_batch or repository-reflection fallback for providers that do
not implement it.

The SQLite provider owns receipt lookup and source-aware atomic
submission. It pins the generation before taking the repository
write lock, matching explicit forgetting's lock order. During review
catalog reconciliation, a busy generation refuses receipt lookup
rather than waiting across the catalog transaction. The original
provider receipt digest, tombstone check, transaction, failure and
lost-receipt recovery behavior remain in place. This closes the
review/provider storage boundary, not the rest of the L3 plugin's
internals or Python review effect facade.

Actual rebuilt Portal image advertises ABI 5. 88 focused tests pass;
278 broader focused tests pass, including both portable and native
reviews, source dependency presence and malformed references, receipt
recovery through a provider exposing only the review port, explicit
missing capability and busy-generation refusal, forgetting after
producer validation, durable checkpoint, L3 selection, memory
maintenance, identity and generation lifetime. The standalone
exception-disabled review-state CTest passes. Unsuppressed Memcheck
reports zero definite/indirect/possible loss and zero access errors
(200 reachable bytes in the pre-existing Lease registry). Actual TLC
and generated relation conformance pass the two review-state positive
models and seven expected invariant counterexamples; topology has
not changed. Contract mypy reports three pre-existing diagnostics in
native_logical_state and native_file_registry, neither modified by
this change. No production activation, remote CI or full release
claim.

### Independent human configuration CLI consumes the resident's actual owner port

The native executable now implements the complete existing identity
show/refresh and control status command subset, without importing
Python or reconstructing the resident projection. A closed
ConfigurationQuery declaration supplies both the listener's exact
allowed method set and the independent human CLI's request method.
Offline identity show obtains the exact runtime lease, consumes the
existing read-only native identity owner and emits the legacy parsed
JSON contract (including losslessly preserved wide numbers). Offline
refresh and control status refuse. A true busy lease permits only the
private same-user Unix socket; an absent, untrusted or failed socket
does not fall back to persisted inspection. Neither the model-facing
tool surface nor resident execution dispatch is involved.

The client is a one-shot external human process, not a new resident
scheduler. It uses one monotonic deadline for the byte exchange,
bounded MessagePack frames and exact correlated typed response.
Missing or malformed terminal receipt after submission is explicitly
unknown; no retry or storage fallback. Known owner error details
(including projection-available evidence) survive the CLI boundary.
The server's existing FF identity lane, generated ingress/outbox and
HumanSessionPhase topology remain unchanged.

Actual independent exception-disabled native executable rebuilt;
no CPython dynamic link. 60 broader focused endpoint/identity/control/
human-resident cases pass, plus eight additional input/namespace
refusals, including actual local socket CLI comparison with the
pinned Python legacy CLI, identity refresh during a held provider
stream, busy SQLite refusal, wide unrepresentable projection and
Compact epoch publication. All 31 targeted identity/configuration
cases (including actual private native socket resident dogfood) pass
under unsuppressed Memcheck with errors-for-leak-kinds definite,
indirect and possible. Targeted generated HumanSessionPhase
conformance and actual TLC pass HumanSessionPhase and the existing
IdentityConfigurationSafety (260 distinct states). Seven focused
native bootstrap/configuration/identity/control CTests pass.
The production public entry and remaining domain owner graph are
still not certified; no live activation or remote CI.

### Native L3 directory consumes coherent provider binding evidence

The general Memory registration/selection path and the native directory
adapter now depend on the narrow GenerationBindingPort. They consume
catalog identity, detached registration facts, exact committed binding
facts and backend readiness rather than accessing a provider's SQLite
repository or catalog. The SQLite-specific generation migration port
retains its separate implementation operations. The provider reads the
catalog head and associated provider in one SQL snapshot and observes
the returned repository identity and backend readiness under its own
generation boundary. A failed preliminary registration observation
withdraws the exact newly published candidate without adopting it.

Native directory ABI 4 (L3Directory contract version 2) now requires
positive actual backend readiness for a successful exact settlement.
A changed committed catalog, mismatched repository or unready backend
each has its own typed refusal; none publishes selection. The original
generated Binding phase, work token, registration lifetime gate and
lost-receipt/no-replay behavior remain unchanged. The portable oracle
keeps the original selection policy, with the same narrowed provider
observation interface. The stronger native settlement explicitly
refuses a provider callback that claims success without a ready backend.

Actual rebuilt Portal image advertises ABI 4. Final focused regression
237 passed, covering provider-only detached boundary, one committed
catalog snapshot, exact registration compensation, real generation
swap and maintenance, module lifecycle and memory review. The
exception-disabled standalone module-roster driver passed CTest and
unsuppressed Memcheck (all blocks freed, zero memory-access errors,
three standard descriptors). Generated L3BindingPhase conformance and
actual TLC pass the two positive models, including L3BindingSafety
(1,438 distinct states), and eight expected invariant counterexamples
including the new unready-backend mutant. Contract mypy retains the
same three unrelated diagnostics in native_logical_state and
native_file_registry. This does not claim that the full plugin graph
or production resident entry has been migrated; no live activation or
remote CI.

### Coherent native settings snapshot and atomic patch receipt

Model-host ABI 145 adds a generic fixed-key settings snapshot/patch
contract on the existing FF storage lane. The existing Settings Store
validates the ordered unique key set and unique write subset before
opening a transaction, captures the actual prior values, applies the
patch, reads the actual resulting values (including SQLite trigger
effects), and settles COMMIT before returning either snapshot. Reads
observe one SQLite transaction. Invalid stored text or readback
triggers a refusal/rollback with the existing typed storage and cleanup
extent; no proposed patch is reported as stored data. The shared UTF-8
validator was extracted without changing its wire-validation behavior.
The model port definition and Portal conversion both carry the new
typed command/receipt, and the extension and independent executable
link the exact new model-host SONAME.

The LLM_SETTINGS facade now exposes that generic snapshot/patch
contract. Native composition requires it, without a per-key or Python
transaction fallback; an independent snapshot nested into an
explicit staged plugin batch refuses rather than silently committing
outside that batch. Portable owners implement the same detached value
contract. Cache Reminder remains the optional plugin and owns its
private keys, policy interpretation and transient presentation/timer
behavior. It reads all four settings through one owner call and
consumes the exact before/after patch receipt, removing the previous
separate pre-patch read and post-patch settings materialization. The
native storage owner does not know cache reminder key names.

Actual rebuilt rich Portal image advertises snapshot capability and
links libpal_native_model_host.so.145. 335 focused native model,
configuration, cache reminder, control and port regressions pass,
including single-call evidence, concurrent committed snapshots,
exact before/after trigger effects, invalid storage readback rollback
and independent pinned legacy cache CLI comparison including wide
decimal and Unicode values. Final direct cache/settings suite 85
passed. The rebuilt exception-disabled standalone executable and
complete bundle also link ABI 145; 57 private focused independent
endpoint/identity/control/human cases and nine CTests pass. The
standalone settings driver under unsuppressed Memcheck frees all
blocks with zero access errors and three standard descriptors; the
actual private identity/configuration socket resident dogfood also
passes under Memcheck. No new state-machine topology; this is a
synchronous SQLite transaction on the existing owner lane. Contract
mypy retains the same three unrelated diagnostics in
native_logical_state and native_file_registry. No live activation or
remote CI, and the full production ownership/source gates remain
incomplete.

### Manifest-free independent Native bundle deployment

The actual exception-disabled independent executable now accepts
`dialogue --runtime-root ...` and `dialogue-socket --runtime-root ...`
without a manually authored deployment JSON. The generated logical
image roster comes from the same CMake targets as the bundle install.
The loaded Model Host is observed relative to the actual executable
(build adjacency or installed lib/pal-native). The fixed roster
observes bounded regular non-symlink files, stable inode/size/time
evidence, explicit close results and SHA-256 revisions. Persisted
endpoint declarations supply logical names only; neither runtime
metadata nor provider-name inference can choose an executable path.
This is trusted immutable bundle provenance, not signature
authentication. System CA/default proxy policy remains explicit in
this composition; the existing operator manifest supports custom
image paths and transport policy.

The manifest-free composition uses the same persisted Identity owner,
Memory and passive Checklist declarations, exact runtime lease,
migration fence, authenticated restore, settings and model catalogue
owners. The passive schema declarations are shared with the explicit
manifest parser. Missing/incomplete bundle observations refuse before
key/checkpoint opening. No active endpoint is invented. Explicit
manifest mode remains separate; a missing/invalid explicit manifest
does not fall back to the bundle. A human catalogue refresh permits
new persisted endpoint declarations but checks that the complete
built-in image inventory still has its admitted revisions. A changed
on-disk image refuses without retiring the admitted generation. The
existing explicit deployment route remains available for deliberate
image replacement. Bundle validation is a synchronous cold human
configuration observation, not a warm-turn path; the existing
source interface is retained.

Actual native executable and complete bundle rebuilt (ABI 145,
no CPython dynamic link). Ten new private regressions pass, including
a real installed-and-relocated native bundle with Python/loader
overrides removed, no manifest ordinary text and local socket,
warm checkpoint restore, authenticated Memory-only to Checklist
addition, live persisted model addition/refresh, model and effort
switch, missing/unknown native declarations, absent/symlink/FIFO
image refusal, and replacement-image refusal with the old resident
generation still able to answer. All ten new cases passed under
unsuppressed Memcheck with definite/indirect/possible losses and
access errors treated as failures. 87 broader focused independent
regressions pass; final shared passive declaration refactor was
rebuilt and 13 directly affected tests passed again. Nine focused
CTest cases pass, including private relocation install. Generated
HumanSessionPhase conformance and actual TLC pass HumanSessionPhase,
HumanSessionSafety and UnselectedModelSafety (2,340 distinct
states). No new lifecycle topology. The production source gate
still reports 20 known Python construction/call sites and no
production run command. This is the real independent ordinary-human
graph, not certification of the full production plugin graph. No
live runtime activation or remote CI.

### Independent native insert-only endpoint declaration owner

The standalone exception-disabled bootstrap now accepts an explicit
canonical endpoint record through `llm add --declaration ... --runtime-root ...`.
The same catalogue field .def generates typed input decoding and SQL
column/bind projections. The strict raw object splitter refuses
duplicates throughout the input while preserving opaque wide discovery
numbers verbatim. No provider defaults, credential discovery or policy
inference are performed by bootstrap. The request names a native model
image logically and must contain canonical lists. The operation makes
no claim of actual SO admission or credential availability.

The exact existing offline runtime lease and migration fence protect
the write. Under BEGIN IMMEDIATE the native inventory validates the
persisted schema and all rows. Existing identities are refused rather
than replaced or silently upserted without history replacement guards.
The complete readback must match the original rows plus the candidate;
SQLite write-side effects cause rollback. Active selection, effort
settings and credential storage are unmodified. The receipt reports
transaction settlement and cleanup; no success is reported before
commit and lease release.

47 focused independent endpoint list/delete/add regressions passed,
including the independent pinned legacy repository comparison at
278746586f47da59a16db6e36b60e8378a3792bf, a wide opaque discovery integer,
invalid input, duplicate insertion, lease and migration refusal,
trigger abort/rollback/ignore and unintended mutation rollback. A
private end-to-end case uses the real `llm add`, then starts the actual
manifest-free native bundle from an empty canonical catalogue, selects
the new endpoint through the human confirmation flow, generates against
a local synthetic provider and restarts from its authenticated
checkpoint. The final rebuilt native bundle links model host ABI 145
without CPython; all 23 new cases pass with unsuppressed Valgrind
Memcheck (definite/indirect/possible losses and access errors are test
failures). No new state machine topology. This is not replacement of
the full legacy CLI wizard or of the still-pending live catalogue
mutation/replacement owner. The source gate independently still reports
20 known old Python construction/call sites, no full production run
entry. No deployment or remote CI.

### Independent native initialization of a fresh storage root

The actual independent bundle now exposes `init-storage --runtime-root ...`
for a new private root. Previously even this independent graph depended
on Python or a fixture to create its SQLite schema. The new cold
initializer creates the four tables required by the current independent
human graph (endpoint catalogue, settings, persona and preferences),
sharing the exact persisted endpoint identity constraint with the native
inventory reader. The existing Native Identity Owner initializes and
decodes the default profiles; no duplicate persona or projection policy.
Optional TOML admission uses the same native configuration owner as
startup. The empty catalogue is verified before publication; no model,
credential, plugin, checkpoint or service is configured by initialization.

Preparation takes the actual native/legacy root lease and migration
fence, checks the root's private ownership and refuses non-pristine
state, including a previous incomplete attempt or an existing database.
SQLite schema and default transactions occur in an exclusive private
staging directory. Only the complete synced mode-0600 file is published
via a non-replacing hard link and root directory sync. Cleanup is
scoped to the staged inode created by this attempt; preparation,
publication, cleanup and lease failure retain their distinct status and
durable extent. No existing runtime data is modified.

The independent pinned legacy schema checker accepts the actual native
file; default identity records compare equal to the independent old
repository (excluding creation timestamps). 61 focused independent
storage/catalogue regressions passed. An additional controlled file-size
limit exercises actual SQLite I/O failure and proves no partial public
database. All 15 new cases on the final rebuilt executable pass
unsuppressed Memcheck, including I/O failure, concurrent initialization,
non-pristine root refusal and a fresh root with no Python-created tables:
native initialization, empty-model startup, native endpoint insertion,
explicit model selection, local synthetic provider dialogue and
authenticated checkpoint restart. Nine focused CTests pass. No new
state machine topology. The bundle links ABI 145 without CPython;
the source gate remains at 20 known old Python construction/call sites
and no full production run command. This does not replace the full
legacy setup, migration, credentials or plugin lifecycle. No live
activation or remote CI.

### Admit new endpoint configuration through the real model-image policy

This strengthens the prior insert-only cold catalogue owner: a parsed
Row cannot itself authorize a write. The actual Model Host exports an
offline candidate operation using the same policy compiler, descriptor
validation and registry shape/strategy identity checks as startup.
The admitted value is move-only and required by the SQLite insertion
operation. It is not a mount, generation pin, access selection or
provider submission permit. No credentials are resolved; optional paid
access policy terms remain distinct from runtime binding.

The native CLI requires the full actual bundle, reads the same admitted
dialogue TOML values, observes the trusted executable-relative image
roster, performs candidate policy admission, and observes the roster
again before the transaction. Refusal retains safe policy, image,
registry join and lease failure evidence; no unverified candidate is
persisted. No new per-request admission or provider-name strategy
dispatch in bootstrap, no compatibility fallback. Custom explicit
deployment insertion, live catalogue mutation, replacement guards and
full host binding remain separate work. The additive inspection symbol
does not alter existing model host port or image ABI.

65 focused independent policy, insertion, fresh storage and bundle
regressions passed, with two additional subscription declaration cases
passing. The final rebuilt independent executable passes all 40
focused insertion cases under unsuppressed Memcheck, including actual
four-shape descriptor admission, incompatible effort/assembly/access
policy, unknown capability, excessive capacity, unknown image,
installation/relocation, missing or wrong-identity actual SO, rollback,
and local synthetic provider dialogue/restart. Actual subscription
configuration is examined without credentials or a provider request.
The rich extension and model host were rebuilt; its initial policy
test refused stale shape ABI artifacts as expected. Rebuilding the
complete matching shape/assembly/strategy set and driver resolved the
artifact mismatch; all three focused rich policy/declaration tests
passed. Nine focused independent CTests passed. The new compiler
translation unit uses the actual exception-disabled, Lease-checked
model build flags. No new lifecycle topology, no activation/remote CI.
The production source gate still identifies the same 20 old
construction/call sites and no complete production run entry.

### Independent native offline SQLite L3 inspection

The standalone native executable now implements the established offline
`memory inspect [sqlite_vec_l3]` and `memory providers` operations. A
separate SQLite-provider read adapter (not the generic L3 directory)
captures the committed catalogue provider and published generation
together, holds the exact existing shared generation reader lease, and
reads the inventory in a SQLite read-only transaction. Counts and
recent failure records are typed owning values; only human CLI
presentation converts them to JSON. No vector extension, credential
owner or embedding transport is loaded. The configured embedding
identity uses the legacy exact fingerprint, Unicode spelling,
normalization and ordered list of configured endpoint identities. It
does not represent mounted backend readiness.

The offline runtime lease, no-follow storage observations and exact
file identities prevent accidentally reading another generation.
Missing, non-SQLite, retired, collected and invalid generation
bindings refuse instead of electing another provider. Unknown schema
or contended read lock produces no partial success. Existing public
embedding migration journal fields retain raw wide JSON values;
unknown private fields are not emitted. An incomplete journal can be
observed without performing a migration; unrelated LLM configuration
markers do not gate this read.

80 focused L3, fresh storage and endpoint configuration regressions
passed before the final typed-inventory refactor. All 27 direct L3
cases passed on the final exception-disabled independent image under
unsuppressed Memcheck, including actual repository-created SQLite
generations, independent pinned legacy CLI semantic comparison of four
embedding configurations, Unicode and arbitrary-width migration facts,
exact failure ordering, active/retired/missing-document distinctions,
empty generation, shared/exclusive reader lease, uncommitted SQLite
writer read, invalid bindings, missing storage, symlink/FIFO refusal,
malformed/duplicate journals and existing runtime lease contention.
The tests hash the durable database bytes before/after. Nine focused
CTest cases passed; no new state-machine topology. This is the cold
provider inspection owner only; no claim of live L3 lifecycle, index
mutation, embedding migration or full Memory cutover. The production
source gate still identifies 20 old Python construction/call sites
and no production run command. No live activation or remote CI.

### Native one-shot ordinary-human side-question generation

The independent human session now publishes `/btw <question>` through
the existing native route owner. It retains the exact closed ordinary
semantic selection and committed preamble, and seals a separate R
projection. A cold side request renders a detached fixed epoch but
does not publish it. There is no main L1 opening, reference acquisition,
history close, prefix promotion or checkpoint operation. The shared
retained-opening compiler validates the actual measured receipt, and
the side projection checks its exact epoch and selection before
submission.

The existing dialogue phase and model FF operations join one actual
ordinary text response and usage receipt, including refusal or
interruption. Opening/Joining may now return to Ready without Save
only for the explicit side branch and after physical settlement. The
generated Jacquard relation checks against its emitter; separate
DialogueTransientSafety checks no-publication, physical finish,
stop and exact credit guards, with explicit counterexample mutants.
The existing ordinary history lifecycle retains its Save gate.

Host ABI 146 and image ABI 95 introduce explicit side-question
generation purpose. The model host rejects a side request with the
resident logical scope and passes the distinct purpose to the selected
image. Its existing stateful continuation implementation remembers
only conversation responses. Semantic Compact also passes its
distinct purpose. No provider-specific branches in the dialogue
owner, no model tool surface or model-authored command dispatch.

Final rebuilt independent bundle and both direct native drivers:
72 focused dialogue/model catalogue/four-shape stream/relocation
regressions passed. Cold and warm side questions, unchanged durable
checkpoint bytes on a warm side-only session, failures, unsolicited
tool-shaped response refusal, actual stream interruption, post-side
ordinary generation and restart all passed. Each of the four actual
shape SOs passed normal and side streaming cases; additional actual
Gemini stateful side case proved disjoint continuation scope with
the following ordinary request in the same process. All 14 direct
side/shape/interruption cases passed unsuppressed Memcheck. The
rebuilt rich extension and matching image set passed eight targeted
policy, preparation and history-contract regressions. Nine focused
CTest cases passed. The full native dialogue formal harness passed
26 positive models and 85 expected invariant counterexamples (111
reports), including the new side-question safety model and mutants.

This is an actual native serial ordinary-human one-shot dialogue
path, not certification of the original concurrent side session or
its plugin context. Full production plugin/sidecar composition and
the remaining Python business owners are still cutover requirements.
The production source gate remains at 20 known Python construction/
call sites and no complete production run entry. No live activation
or remote CI.

### Independent native parallel side slot

The ordinary and one-shot side generation paths now have separate
owner-affine operation slots, exact ticket namespaces and generated
Jacquard lifecycle relations. The side slot holds the immutable
closed-history selection captured before the ordinary turn publishes
its next record. Retained preparation checks the original selection
and measured receipt; it need not inspect or rebuild the new main
history to finish. Both slots use the same semantic text observation
reducer and the existing bounded FF model port. Exclusive control,
compact and close refuse until outstanding side credit is settled.
The main Save gate remains unchanged.

Host ABI 147 adds the monotonic usage-ledger revision; image ABI 95
is unchanged. The resident accounting observer adopts only newer
snapshots and preserves explicit incomplete accounting if a physical
receipt is missing. Reverse-order actual ledger responses test this
contract. Generated SideQuestionPhase and the DialogueParallelSideSafety
product with the ordinary phase verify independent receipt credit,
exclusive control separation and the absence of side checkpoint
authority. Actual guard and lifetime behavior is tested separately.

The direct native driver uses an actual Anthropic shape and a private
loopback provider that withholds both terminal responses until both
physical requests have arrived. Another case captures the side
selection while the ordinary record is active, settles the ordinary
checkpoint before consuming the side preparation, then verifies the
side request still excludes that new record. Five physical model
requests advance the ledger to revision six, while a cold restore
recovers exactly three ordinary records. The test checks stale
tickets, refused exclusive control, and distinct active slot counts.
Native concurrent driver also passed unsuppressed Memcheck.

Final rebuilt independent bundle: 73 focused actual dialogue,
catalogue, four-shape stream and deployment regressions passed.
The rebuilt rich extension passed eight targeted policy/history
contract cases. Ten focused CTest cases passed, including reverse
ledger observation. Full actual dialogue TLC harness passed 28
positive models and 87 expected mutant counterexamples (115
reports). The human socket adapter remains serial; this stage
establishes concurrent core ownership, not concurrent external
presentation, tool-context composition or complete production run.
The existing 20-site Python source gate remains open. No activation
or remote CI.

### Human session's scoped side-opening contract

The actual native HumanDialogueSession now supplies its ordinary
text join adapter with a scoped HumanSideIngress. Serial and
concurrent side requests share the same literal-question grammar
and owning bound text recipe; the latter uses the selected catalogue
receipt already acquired for the ordinary request. It captures a
side epoch through the native owner without recursive general
command consumption or a second control-plane route lookup. The
warm path keeps no extra fixed author bodies. The recipe accepts only
a distinct nonzero admitted human scope and a valid side command;
there is no tool or general command dispatch through this interface.

The real human session fixture exercised two independent provider
requests with the private loopback terminal barrier, including
case/alias/leading-space human syntax, same-scope and absent-scope
refusal, refusal of non-side and empty-side commands, and a second
side attempt refused while the slot was busy. The next case captured
the side question and completed the main durable checkpoint before
joining side preparation. All five physical requests used the actual
Anthropic image; only three ordinary records survived cold restore.
The existing native human session remains nonreentrant and uses
unchanged generated lifecycle topology. Six focused side cases
passed; the new human-session parallel case passed unsuppressed
Memcheck. A broader socket/human/shape/side selection passed
27 cases with 35 deselected, no skips.

This exposes the exact typed receipt path to a native adapter;
the actual local socket scheduler still needs independent
presentation and receipt watches. No live activation or remote CI;
the complete native production source gate remains open.

### Actual private local socket concurrent side replies

The existing local human mailbox now recognizes a valid side-command
head only while the ordinary text receipt supplies its scoped ingress.
A distinct peer holds one exact side route/id and outbox credit;
status and interrupt retain their own short-lived third-peer route.
Deferred heads retain their classification and remain FIFO. No
model output or tool route participates in this admission.

The local adapter watches ordinary and side native receipt fds
independently using one physically joined libuv watch type. Callbacks
only report readiness; both operation slots advance on the owner
thread. Each reply has its own optional streaming prefix and terminal
frame batch. If the ordinary terminal arrives first, its durable reply
is delivered without waiting for the side. The side's still-owned
exact ticket and fd are rejoined after the ordinary human call returns;
the local watch may detach but never consumes provider operation
credit. The host validates the outstanding side ticket and fd before
resuming it. If the side finishes first, its peer receives the
terminal while the ordinary provider is still open. An explicit
interrupt targets the current ordinary receipt when present, or the
remaining side receipt. Disconnect/delivery failure never retargets
or resubmits a provider request. New ordinary requests and exclusive
control remain FIFO until the outstanding side settles.

On the final exception-disabled, Lease-checked independent bundle,
79 focused dialogue/endpoint/four-shape/relocation regressions passed
with no skips; ten focused CTest cases passed. Five actual private
Unix-socket/SSE scenarios passed unsuppressed Valgrind Memcheck:
ordinary-first and side-first terminal barriers, interruption of the
remaining side only, disappeared side peer, and queued ordinary
input on the side peer. Tests check physical concurrent provider
entry, correct per-peer preview/request correlation, active-slot
counts and actual accounting, exact cold restart history, and no
side text or response in subsequent ordinary projections.

Actual formal harness passed 29 positive models and 92 expected
mutant counterexamples (121 checked reports). The new
LocalParallelReplySafety guard model explored 299927 distinct
states and rejected same-scope credit, foreign terminal, lost
detached credit, wrong stop target and ordinary overtaking mutants.
Existing generated listener, outbox, ordinary and side operation
phase checks still pass; the adapter proof supplements rather than
replaces actual physical receipt tests. Model and IR ABI unchanged.

This is the independent private human text socket composition; the
original plugin-supplied side context and complete production
composition remain outstanding. The source gate was rerun against
the rebuilt artifact and still identifies the 20 old Python
construction/call sites; no complete production run command. No
live activation or remote CI.

### Physical channel hub directory in actual resident composition

The native bootstrap now constructs one owner-affine C++ HubDirectory
before the runtime graph, replacing the per-hub native factory in
the actual existing ChannelRuntime composition. The directory owns
physical identities, stable monotonically assigned mount pins,
the existing Jacquard HubOwner instances, transition epochs,
diagnostics and recovery identity. Native listing supplies publication
filter/order and recovery observation. Exact generation retirement
requires the committed absent state; a selected recovery mount
cannot enter physical removal. Same-name rediscovery acquires a
different mount and old pinned facades refuse read/update/lifecycle
operations. Transition epochs advance on the committed
BeginTransition edge only, not candidate preparation, abort or a
repeated transition. The Python map associates actual provider/payload
adapter objects with native mounts; provider effects and callbacks
retain the existing transport boundary. No channel send or external
connection capability is changed.

New Portal class/typed row converters bind the actual bootstrap; the
legacy per-hub facade remains for independent differential tests.
Owner-loop marshaling covers physical discovery, enumeration,
publication, diagnostics/inspection and retirement. A failed
visibility projection observes the candidate then restores the exact
prior lifecycle and committed epoch. No parallel Python epoch update
occurs in the directory composition.

Final rebuilt rich extension: combined targeted channel lifecycle,
attachment idempotence, native buffers, native route, actual private
runtime app startup/dialogue/shutdown and boundary suites reported
270 passed and one failed. The failure is the existing
test_runtime_imports_have_no_cycles cycle in File code
(file_edit -> native_file_text -> native_logical_state ->
native_file_async -> file_edit). Running the same AST test on an
independent archive of the exact predecessor 061195f1 produces the
identical cycle; it is not newly introduced and remains a release
gate. No tests skipped. The native hub/route/buffer CTest suite ran
3/3 after building the missing route driver. The final native hub
driver passed unsuppressed Memcheck with zero bytes remaining,
zero errors and three standard descriptors. The typed facade passed
its focused strict mypy check. The actual channel formal harness
passed four positive models and eight expected invariant
counterexamples, including the new directory model (3294 distinct
states) and five guard mutants. Existing generated logical and
publication topology is unchanged.

This retires Python physical directory authority in the actual
native-profile composition, not the entire Python ChannelRuntime
or its provider/transport lifecycle orchestration. The independent
production graph and remaining source gate are not complete. No
live activation or remote CI.

### Retire the pre-existing File value-import cycle

The source architecture check on predecessor c175a70b identified a
nine-module strongly connected File/LogicalState component. The
remaining shared wire types, policy/result codecs, detached native
plan DTO/decoder, input validation and result presenters now live in
the two existing passive file contract modules. The async presentation
adapter consumes those values directly rather than importing the
higher-level FileRead/Write/EditTool or native registry implementation;
type-only links remain explicitly TYPE_CHECKING. The existing path
resolver is still supplied by the same adapter at the same point.
Logical state and physical operation paths, provider/helper
authorization, cancellation and effect settlement are unchanged.
The legacy value/function import names are aliases. Line-offset
helpers have one passive implementation. No new native owner or
native state-machine topology was introduced.

The real whole-repository AST import-cycle test and fresh-interpreter
passive-value import check now pass. Forty detached value inputs
(input refusals/acceptance, Unicode line offsets, plan presentation,
registry receipt encoding) compared exactly against an isolated
archive of predecessor c175a70b. Final focused portable File,
passive contract, architecture boundary, native channel and actual
private runtime app suite: 209 passed. Actual native pure text
shape/diff corpus: 11 passed, 15 deselected for the partial build.
All 120 source files in mypy-contracts.ini now pass.

The broader native text suite was attempted: the 15 registry mutation
cases refuse at the existing rich-overlay capability gate for
file_registry_helper_prepare, before any file operation. An exact
predecessor archive with the same built extension reproduced this
refusal. This partial build intentionally lacks the full File helper/
async binding; it is not certification of their integration. The
existing exporter worktree change was not overwritten or staged.

The old dynamic-access allowlist remains incomplete: predecessor had
129 unreviewed occurrences; current has 128. The five relocated
already-reviewed range grammar entries retain their existing reasons,
and the new HubDirectory constructor no longer probes its required
symbol through getattr. No new unreviewed dynamic accesses. The
whole dynamic-access gate is not yet green and must not be refreshed
by blanket acceptance. No live activation or remote CI.

### Bind passive native owner contracts once at cold composition

Configuration, identity, checklist, channel buffer/hub/route, module/port
registries, prompt layout/fragments, memory metadata and candidate normalization,
and service-log masking now bind statically spelled declarations with explicit
required ABI versions (where the extension exposes them). Future buffer/checklist
creation and detached memory metadata candidates retain their original admitted
constructors. The helper validates declarations without invoking constructors;
constructor errors propagate with their original cause. Native-profile bootstrap
composes a passive owner bundle before memory recovery/migration and transfers
the same owner identities to its consuming facades. This does not yet admit
all other resident owners before reconciliation or replace the Python bootstrap.

224 focused actual-native and architecture tests passed, plus four new
cold-contract tests (including real native frozen factories and deliberate
ABI refusal before memory recovery/migration). The extended actual bootstrap
identity-transfer regression passed. Contract mypy passed all 120 files;
strict mypy passed the three selected new/boundary files. The dynamic-access
inventory drops from 128 to 92 unreviewed occurrences without any new
occurrence or whitelist refresh; the overall gate remains open.

The source gate still refuses at 20 known old Python construction/call
sites, and the private standalone binary does not advertise production
`run`. No native implementation, state machine, deployment, or remote CI
changed in this stage. Full independent resident release is not certified.

### Move authored fragment priority ordering into native Prompt layout

The actual native ordinary Prompt facade now supplies original provider
registration/emission ordinals, without Python's priority presort. The
existing C++ value layout owns the stable priority pass before region
placement and returns original source ordinals for both accepted blocks and
refusals. Overlay order is preserved. Cold and warm L1 surfaces consume the
same layout and do not invoke the portable sorting path. Public inspection
and the separate failure-specific prompt keep their existing ordering.
The native binding explicitly requires PROMPT_FRAGMENT_ORDER_ENABLED=1,
so an earlier extension cannot silently accept the new input contract.

A mixed-priority differential corpus exposed a pre-existing native
developer-region mismatch (raw zero priority versus the legacy secondary
rank's zero-as-1000 rule). The native comparator now preserves the latter
rule while keeping the original priority in the source ordering and
detached metadata. Forty deterministic fixtures, each with three providers
and 36 contributions including negative/zero/tied priorities, compared
both PromptIR and canonical request fields against the exact c0906dbf
Python compiler (excluding independently generated message IDs only).
All passed; the corpus is also a permanent focused regression. Priority
ordered first-refusal, native cold/warm L1, and old-ABI refusal have
explicit regressions.

The exception-disabled native layout driver passed CTest and Memcheck
(0 errors, zero allocated blocks at exit). Rebuilt the existing rich
partial extension with the changed layout and flag, preserving its
pre-existing File async/helper omissions. Final actual-native and
architecture focused suite: 97 passed. Separate portable prompt context
and infrastructure tests: 32 passed, one unrelated Bunshin test deselected.
Contract mypy passed all 120 files. This is a pure value relation, not
a lifecycle state-machine change. No performance or whole-process leak
claim, no production activation, no remote CI. The production source
gate still identifies 20 old Python construction/call sites.

### Native roster for human configuration publication

The actual Native-profile bootstrap now binds a separate instance of the
existing native PortRoster for configuration operation names and exact
opaque binding identities. MainContext's old authoritative Python dict
is replaced by the typed mapping facade; CoreConfigurationService consumes
that same instance. Module handles retain one detached publication record
before publishing a batch, allowing exact rollback after a missing
publication receipt. A retired generation cannot remove a replacement
even if it reuses the same module ID and Python callback object. Publish
requires every name vacant, serialized through the existing port adapter
binding lock; no new lock or native relation was introduced. The native
roster owns membership and publication receipts, while Python retains the
configuration callbacks and existing human RPC/lifecycle boundary. No
operation, dispatch authority, or authorization policy was added.

Focused actual-native, portable configuration, module/port lifecycle,
architecture and private runtime tests: 90 passed, plus one focused
lost-publication-receipt rollback test. The actual native bootstrap
regression queues an ordinary read-only configuration request, withdraws
and replaces its generation with the same callback, and confirms the
queued old binding refuses without invoking the replacement. Concurrent
passive publication claims admit exactly one binding; colliding batches
leave no partial names. Both contract mypy (120 files) and focused strict
mypy (three files) pass.

Rebuilt the existing exception-disabled PortRoster driver; CTest passed.
The unchanged generated PortNameRelation and PortRosterSafety were
checked with the pinned TLC jar, and all three expected counterexamples
(ExactWithdraw, BatchAtomic, ContractStable) were reproduced. These prove
the stated membership relation, not arbitrary callback semantics. No
native state-machine changes, live activation or remote CI. Independent
production Resident and the old Python source gate remain outstanding.

### Admit native History and Memory contracts before recovery/migration

Actual Native-profile composition now binds its cut factory, native L1
payload factory, the initial L1 store and checkpoint metadata codec before
MemoryStorage recovery/migration. Default Native startup no longer
selects a Python L1 when the required cut/payload capability is missing.
It also refuses missing passive projection, context, archive, compact and
direct table-reader contracts at cold binding. This checks actual table
construction, not only advertised flags. Explicit old experimental pilot
selection remains unchanged. The L3 directory and review-state/store
factories join the existing passive owner bundle.

Detached/borrowed native table construction retains the previously
admitted free readers and constructor instead of looking up mutable module
attributes again; the catalogue identity and review store factories do
the same. Required checkpoint metadata declarations are explicitly bound.
No provider operations or tool execution were changed. The actual
bootstrap identity regression verifies the same L1 store, cut factory,
checkpoint codec, L3 directory, review policy and review-store factory
reach their consuming facades.

251 focused native Memory/History/archive/review and private-runtime plus
architecture tests passed; 24 additional focused history-control and L3
membership tests passed (13 overlap the first suite). Explicit-pilot
and claimed-but-missing table method regressions also passed. Eight
deliberately incompatible ABI declarations refuse before storage recovery
or migration. The frozen factory test mutates the private module's
declarations after binding and proves new detached tables and review
store instances still use their admitted constructors. Contract mypy
passes 120 files; selected strict mypy passes four files. The unreviewed
dynamic access inventory drops from 92 to 76 with zero new occurrences,
without changing the whitelist. No new C++ or state machine was required.
The existing 20-site source refusal and full independent Native Memory/
Resident orchestration remain outstanding; no production activation or
remote CI.

### Require the default Native Model data contract at cold startup

Default Native-profile bootstrap now refuses an incomplete model-service
declaration instead of selecting Python settings/catalogue/usage owners.
It binds the exact ModelHost constructor and the current settings snapshot,
effort, selection, endpoint configuration/catalogue revision, usage and
public catalogue ABI declarations before MemoryStorage recovery/migration.
NativeModelHost consumes the admitted constructor and data declaration
record. The actual constructed binding is checked for the required data
methods, before any model settings transaction; a missing method joins
the newly constructed lane, retaining cleanup evidence on failure. This
actual-method check occurs at host construction, not in the earlier
declaration-only binding. Ordinary explicit experimental pilot selections
retain the prior optional-feature behavior. The existing access,
generation, tool surface, provider/transport strategy and request
admission semantics are unchanged.

Ten deliberately incompatible model declarations refuse actual bootstrap
before memory reconciliation. Other regressions establish that declaration
inspection invokes no constructor, a frozen contract retains its
constructor and versions even after private module attribute replacement,
missing actual methods join the constructed lane, and a contract cannot
be reused for another extension. A real private bootstrap verifies the
same admitted contract reaches ModelHost and the actual native settings,
endpoint catalogue and usage adapters share that host.

91 focused model data/settings/selection/inventory/accounting, native
Memory/Channel/configuration bootstrap, private runtime and architecture
tests passed. Contract mypy passed all 120 files. The unreviewed dynamic
access inventory drops from 76 to 55 without new occurrences or changing
the whitelist. No native state machine or C++ implementation changed.
The 20 old Python construction/call sites remain in the source gate,
including LLMRuntime orchestration; this is not whole native service
or release acceptance. No live activation or remote CI.

### Independent native endpoint presentation transaction

The independent no-exception executable now accepts a human, offline
`llm update <endpoint-id>` for the legacy upsert's display_name, notes
and priority fields. The typed patch distinguishes omission from
explicit SQL NULL. No wire/access/enablement/strategy field is part of
the command. It reuses the offline runtime/package lease, migration
fence, persisted inventory and existing SQLite commit/rollback
receipts. The source is loaded inside BEGIN IMMEDIATE, the update is
limited to the requested presentation fields plus timestamp, and the
whole expected catalogue/active setting is verified before commit.
Extra trigger effects, missing endpoints, invalid UTF-8, invalid flags,
competing runtime leases and migration markers refuse. The operation
opens no model image, provider, credential store or history. Priority
can change inventory ordering, not the stored active selection. The
existing insert-only and removal commands are unchanged. Full
wire-changing endpoint replacement and its history compatibility gate
remain separate work.

The actual exception-disabled standalone artifact was rebuilt (including
the new model/endpoint presentation contract). 82 focused independent
native endpoint inspection/insertion/removal/update tests passed; the
final presentation-only suite passed 18/18 again after diagnostic text
clarification. The exact pinned Python 27874658 repository yields the
same presentation and other semantic values, while the native patch
also preserves the raw opaque JSON lexemes and unrelated settings and
credential bytes. Eight targeted Memcheck cases across nine process
invocations passed with definite/indirect/possible loss and memory-error
exit checking enabled. This is one synchronous SQLite transaction,
reusing its existing receipts, not a new lifecycle state machine.
No production activation or remote CI. The production source gate
still refuses 20 Python construction/call sites and the private
standalone artifact still does not advertise production run.

### Admit native persistence and Prompt before public provisioning

The public native startup selects one immutable module/profile and binds
its native persistence and Prompt owners before provisioning. Direct
compose_runtime also binds them before memory recovery/migration.
Default Native no longer chooses a Python journal on incomplete
persistence ABI or an unmigrated legacy-only checkpoint. Such a root
requires explicit offline migration. Required native Prompt layout and
archive lane declarations also refuse before reconciliation. Explicit
experimental pilot profiles retain their declared portable selection.

The cold binding retains the exact journal constructor (without opening
storage or key), manifest/transaction readers, archive planner, range
and outbox functions, and actual reply-stream and Prompt owners.
RuntimeApp consumes this same bundle, never selecting the profile or
reloading these native declarations. Actual async journal construction
validates required submission/receipt methods and joins a partially
admitted lane on failure. Optional old direct/pilot interfaces continue
to use their explicit mode. Existing archive and checkpoint transactions,
control/extension authorization and business behavior are unchanged.

The private legacy-format test refuses before both new and existing
root provisioning and preserves the old bytes. Thirteen incompatible
persistence/Prompt declarations refuse before memory reconciliation.
Actual Native bootstrap verifies the one admitted profile and identical
bundle reach the consumer; frozen-read tests replace private module
attributes without affecting admitted archive readers. A claimed but
missing async method returns a failure and a joined lane receipt.
194 focused native journal/archive/manifest, portable recovery,
bootstrap and architecture tests passed; the additional one-selection
and frozen-reader regressions passed, and the final focused boundary
suite was rerun. Contract mypy passes 120 files and focused strict mypy
passes seven changed/new persistence files. The dynamic access inventory
drops from 55 to 31, with zero new occurrences and no whitelist change.
No native state machine changed. Full independent resident composition,
20 known source sites and production run remain open; no deployment
or remote CI.

### Restore independent native human model command spellings

The private independent human session now mounts the legacy canonical
`refresh_llm_endpoint` and both aliases `refresh_llm_endpoints` and
`llm_refresh` in the same Native control registry slot. The existing
`/model refresh` spelling remains available. One declaration drives route
publication and verifies canonical/alias identity for the control panel;
aliases do not become separate commands or model tools.

`/model <endpoint>` reads the exact target's thinking configuration via
the existing typed ModelHost effort-read receipt, accepting only an
unapplied storage extent and a matching single endpoint. Missing targets
refuse, no fallback to the active endpoint occurs, and no setting,
provider submission or confirmation is created. The subsequent explicit
`/model <endpoint> <effort>` and `/confirm` retain their existing advice
and selection contract. The pinned legacy 27874658 command declarations
were inspected for the canonical names and one-argument entry. Legacy
interactive switch-step request IDs and Channel presentation parity are
not claimed by this private session change.

The actual exception-disabled standalone executable was rebuilt. Six
focused model refresh, human session, unselected resident and identity
configuration cases passed, including existing local socket control
status compatibility. The test checks aliases and exact target reads, no
additional provider submission or SQLite settings change, unknown inputs,
successful refresh, rejected refresh, model/effort selection and renewed
generation. Five cases rerun under Memcheck passed; ten process reports
contained zero definite/indirect/possible loss and zero memory errors.
The unchanged Jacquard execution/control registry conformance harness
passed eight actual TLC models and nine expected mutant counterexamples.
No new state machine. The production source gate still reports 20 old
construction/call sites; the private artifact still has no production
run command. No production activation or remote CI.

### Admit History and Model data before runtime provisioning

Public and direct Native bootstrap now use a single NativeStartupSelection
entry. It binds the required History store, owner factory and checkpoint
metadata and the required Model data contract alongside persistence and
Prompt before public provisioning. The exact admitted objects reach the
Memory and Model facades; composition does not reselect the profile or
bind those declarations after provisioning. History allocation is in
memory, and Model data binding opens no provider or database. Explicit
pilot selection remains explicit. The remaining mixed-profile source gate
now points at the actual selection call in NativeStartupSelection, not
the removed duplicate selection in compose_runtime; no claim that the
profile matrix or old Python business owners have been retired.

Eight negative public startup cases with incomplete History or Model ABI
cover new and existing roots; they refuse before the wizard is invoked,
without creating the new root or changing existing database bytes. An
actual Native session poisons profile selection and the two binding
functions after selection and verifies that the same History table,
checkpoint metadata and Model data contract reach their consumers.
75 focused startup/profile/contract/source tests passed. Another 99
boundary, storage, model-settings and cold-history cases passed, and
the initially skipped pinned independent 27874658 Python settings oracle
passed on rerun with its actual root supplied. Contract mypy (120 files)
and strict startup mypy passed. Dynamic-access debt still fails its
global gate: 31 pre-existing occurrences, zero new occurrences verified
against HEAD and no allowlist change. No C++ state machine changed.
20 production source sites, the full independent resident and release
acceptance remain open. No live or remote CI changes.

### Independent offline cache policy configuration owner

The standalone executable owns core cache-reminder show/configure with
the typed four-key cache policy patch and coherent settings snapshot.
The settings owner now admits a read-only SQLite connection for detached
inspection, while its existing default writable configure API is unchanged.
The Native policy projects legacy defaults, boolean spellings, minima
and arbitrary-width normalized Unicode decimal values; the CLI accepts
only the specific configured fields. It never opens model/provider
access, writes through a running owner, or creates a database. The
complete patch is validated before the existing offline root/package
lease, checks the migration fence, and preserves actual transaction
and cleanup evidence on refusal.

The actual exception-disabled standalone artifact was rebuilt. The 12
native cache configuration cases (including exact independent Python
27874658 CLI parity) passed; the combined targeted cache, configuration
and endpoint presentation regression passed 46 cases. The rebuilt native
settings store CTest passed. Eleven targeted cases rerun under Memcheck
produced twelve process reports with zero definite/indirect/possible
loss and zero errors. Seven unrelated timeout cases were not selected.
No new lifecycle state machine. The current live resident timer/control
publication is unchanged and remains a separate integration obligation.
The production source gate still reports 20 Python construction/call
sites; standalone production run remains absent. No remote CI or live
activation.

### Native live cache configuration uses the same settings policy

The preceding offline cache policy now has one closed typed Portal
operation on the already-owned ModelHost. It compiles the fixed patch
to one settings snapshot transaction, projects actual before and
after values in C++, and returns storage extent and detached typed
values. The Python-facing reminder plugin consumes that receipt instead
of running its portable projection, integer/default policy or generic
settings patch. Legacy retains its independent implementation.
The default Native cold model data declaration and actual-method
admission include the new operation; absent ABI refuses before
provisioning and missing actual methods join the constructed host.
No new persistent state or lifecycle state machine and no change to
the existing model-host DSO command ABI, reminder timers or protected
extension capabilities.

The actual loaded Portal extension and independent no-exception
executable were rebuilt. The shared offline suite passed 12 cases.
126 targeted Native settings, native startup, cache reminder and
configuration regressions passed, including independent Python
27874658 parity and a real private Native bootstrap configuration
socket read/patch/read with the portable projector deliberately
disabled. 22 boundary cases and 120-file contract mypy also passed;
zero new dynamic accesses (31 pre-existing). Eleven standalone
cases under Memcheck gave 12 clean process reports. The unsuppressed
whole Python pytest process Memcheck is not clean (import/interpreter
losses). A separate minimal actual extension fixture, with site
imports disabled, compared ModelHost initialization/configuration/
shutdown against the same sequence plus successful/read/rejected
cache policy operations. Both returned the same 133,308 definite,
zero indirect and 432 possible bytes and 937 loss contexts; their
normalized loss-record stack multisets were identical. No memory
access error or incremental loss was observed in that differential
fixture; this does not prove whole Python-process leak freedom.
No deployment or remote CI. The independent resident's configuration
listener/timer integration, 20 production Python source sites and
the full cutover remain open.

### Independent resident cache configuration on its actual Model FF lane

Host ABI 148 adds the fixed cache configuration command/receipt to the
public ModelControlInput/Result and host port. Both the Python Portal
adapter and independent resident now submit that operation to the actual
Model owner; policy compilation, SQLite snapshot and projection run on
that lane. The independent host uses the existing asynchronous Dialogue
Control phase, not a synchronous storage wait on the libuv loop.
The detached configuration operation preserves pending human switch
advice and does not create a model submission.

The bounded, owner-only configuration socket accepts the two legacy
cache-reminder method names and only the declared patch fields. Native
CLI uses the offline root/package lease if available; an occupied lease
selects the existing authenticated local socket client and never
falls back to storage after a failed request. Legacy CLI reaches the
same independent owner. While a human generation/control ticket is
running, the scoped listener returns typed busy/not-applied without
reentering that ticket. Independent timer ownership is not yet mounted:
the receipt explicitly reports on_start and timer_owner=not_mounted
instead of claiming live timer behavior. Existing Python plugin timer
behavior is unchanged. Local MessagePack's bounded numeric domain
rejects unrepresentable values; offline arbitrary-width settings
remain lossless, and a failed presentation preserves storage extent.

Rebuilt the actual exception-disabled standalone and ModelHost DSO and
the real Python Portal extension; ldd confirms both resolve ABI 148
from their private build. 41 focused offline, live configuration,
model refresh/switch and unselected-resident cases passed. The live
fixture exercises typed reject/patch/read, two CLI clients, unchanged
model advice through a settings observation, and busy refusal during
a held stream. An additional wide-value refusal regression passed.
57 Native settings/startup tests passed against the rebased Portal
extension, including the independent portable oracle. The rebuilt
C++ dialogue driver passed four focused cases after correcting its
pre-existing stale command/alias count from 6f4cd329 and exercising
the typed owner and wrong-thread refusal. Thirteen cases rerun under
Memcheck passed, including the actual local socket dialogue; 18 printed
process reports had zero definite/indirect/possible loss and zero errors.
The unchanged generated dialogue conformance harness passed 29 actual
TLC models and 92 expected mutant counterexamples. No new lifecycle
state machine. 20 old production source sites, independent timer
composition and full production run remain open. No live deployment or
remote CI.

### Admit all passive startup owners before provisioning

The one NativeStartupSelection now also carries the actual passive
configuration, module/lifecycle/publication and configuration rosters,
native human-control lexer and routes, route/hub directory, memory
policy owners and detached checklist/identity factories. Nothing
opens the identity database before provisioning. The exact retained
identity constructor opens the existing database after provisioning,
before memory recovery/migration, without rereading its declaration.
The same configuration snapshot and passive owner instances reach the
consumers. Native human command lexing binds its three declared
callables once; registry method validation uses explicit typed
members instead of dynamic access. The existing Python extension
callbacks and portable runtime behavior are unchanged.

20 public negative startup cases cover incomplete model, History,
configuration, identity, memory and human-control declarations in
new and existing roots. They all refuse before wizard provisioning.
An actual Native startup deliberately removes the original constructor
and lexer module attributes after binding; consumers still receive
the exact admitted objects and identity is opened and read correctly.
142 focused startup, identity, registry, channel, lexer/control and
boundary cases passed. Contract mypy (120 files) and strict mypy for
five changed owner-binding files passed. The dynamic access inventory
falls from 31 to 30 unreviewed existing occurrences, zero new ones
and no whitelist changes. No C++ state machine changed, no deployment
or remote CI. 20 production source sites and independent full
resident composition remain open.

### Native abandoned L3 generation-fence recovery

Native Bootstrap and the built-in SQLite L3 attachment now consume one
admitted native memory fence recovery service. The old Python
recover_abandoned_fence remains only on its portable/offline caller
path. The native operation uses the existing generation writer lock,
nonblocking SQLite admission and a second catalogue observation
inside BEGIN IMMEDIATE. It refuses a changed selection, missing
database, malformed guard or unexpected guard/catalogue trigger
effects. The guard is restored only for non-retired generations;
marker clearing follows the confirmed guard commit. An unsuccessful
clear preserves the durable marker and returns separate guard and
catalogue extents, so an explicit retry is idempotent rather than
claiming a two-database atomic commit. No underlying memory
document/vector content is rewritten. The operation is a scoped
transaction with diagnostic stages, not a new runtime state machine.

The actual loaded Portal extension was rebuilt and its declaration
is required before provisioning. The built-in plugin's second
recovery entry consumes the same retained Native service, including
on attachment after storage initialization. A real native composition
with an existing fenced generation succeeds while the Python recovery
method is poisoned. Six independent pinned 27874658 reference
processes verify normal, retired, already-restored, absent-marker and
old-guard behavior. Fault tests cover held writer/database locks,
missing/symlink files, malformed guard/schema, rejected writes and
unexpected trigger effects, and guard-committed/catalogue-not-applied
recovery. 135 targeted memory/startup/resource cases passed; the
final schema-hardened extension passed 84 targeted cases with no
skip, plus 22 boundary cases and contract/strict mypy. The actual
-fno-exceptions native fence driver passed seven Memcheck cases
with zero definite/indirect/possible loss and zero memory errors.
The existing MemoryBackendSwap and MemorySwapRecovery TLC positives
and LateWriter negative passed; they are unchanged lifecycle models,
not a proof of the SQLite transaction's implementation. No new
dynamic access (30 pre-existing). Native schema/generation migration,
the 20 production source sites and full independent resident still
remain. No deployment or remote CI.

### Native catalogue schema reconciliation and published head

Native Bootstrap and the built-in SQLite L3 attachment now consume the
same admitted native catalogue initialization service. The packaged
catalogue DDL and legacy binding backfill are single resources shared
by the portable owner and embedded at CMake configuration into C++.
The C++ operation opens the existing/new catalogue, confirms WAL mode,
validates all promised table columns and table kinds, checks the FTS5
declaration, backfills exactly the missing published bindings and
consumes the actual committed, non-retired published head or explicit
absence. The schema/binding/head transaction rolls back on malformed
schema, a corrupt head, competing SQLite owner or unexpected trigger
effects. WAL-mode observation and schema commit extent are separate
receipt fields. The existing initialization lock still serializes the
enclosing generation creation/import; this change does not move the
legacy content-copy or generation-publication transaction into C++.
The native existing-generation fast path consumes the head directly.

The actual Portal extension and exception-disabled catalogue driver were
built. 156 targeted catalogue, fence, memory generation, resource and
startup tests passed, including pinned independent legacy schema/backfill
parity, DDL and backfill rollback, invalid heads, lock contention and a
real Native composition with the Python catalogue SQL poisoned. Five
driver cases under Memcheck passed without loss or memory errors. 28
boundary/source audit cases and contract/strict mypy passed. A local
sdist was built and inspected; both SQL sources and the CMake template
are present. No added dynamic access (30 existing). No new lifecycle
state machine. A partial first-run catalogue containing no published
head still requires explicit cold recovery before the current
bootstrap's pre-initialization fence operation; address that alongside
native generation import/publication, not by silently selecting a
portable owner. Full independent resident and 20 production old-owner
call sites remain open. No deployment or remote CI.


### Native initial generation population and publication

The admitted Portal surface now owns the initial generation data copy and
publication, rather than Python constructing Peewee row lists, binding the
rows, sorting reprs and executing the publication SQL. Native import uses a
fixed table/column contract, one read-only source snapshot (including WAL
contents), prepared statements, explicit missing-column defaults, binary
value comparison in key order and a destination transaction. Canonical
documents, topics, mutation/revision/batch receipts and vectors with known
space provenance are copied; unproven vectors and metadata are discarded.
The original source is never rebound. The existing provider prepares its
private SQLite schema and rebuilds its lexical FTS index through its
existing repository interface, while initial sealing and catalogue CAS
publication are native. The candidate locks refuse concurrent readers and
writers; the catalogue write transaction refuses an already published
head. Candidate seal checks SQLite integrity and embedding space, clears
the change log transactionally, checkpoints and fsyncs before publishing
the generation, binding, head and legacy migration source. Candidate and
catalogue extents are distinct; failures are not reported as successful.
The startup catalogue receipt distinguishes a valid unpublished catalogue
from a published head requiring fence recovery. Existing interrupted
imports can retry through the same initial-generation path.

The actual Portal extension and exception-disabled driver built. 154
focused generation/catalogue/fence/bootstrap/resource cases passed, with
pinned 27874658 portable migration comparisons (including known and unknown
embedding spaces), rollback, lock contention, invalid/mixed space and
partial first-start recovery. Four driver cases ran under Memcheck with no
definite/indirect/possible loss or memory errors. 23 boundary and source
audit cases passed; contract and strict binding mypy passed. The unchanged
MemoryBackendSwap and MemorySwapRecovery TLC positives and LateWriter
negative passed. No added dynamic access (the existing 30 unreviewed
accesses still fail the repository-wide check). The provider schema/index
facet, later generation maintenance, independent resident runtime and 20
old production source sites remain migration work. No new FSM, no
deployment, no remote CI.


### Independent ordinary-dialogue handoff with the actual Execution clock

Closed the previously reproducible full ordinary-dialogue checkpoint
refusal: the explicitly declared Memory v6 / Checklist v1 / Execution v2
roster now mounts the actual native logical-state Store as a passive
clock owner. It decodes canonical v2 lifetime IDs, turn counters, input
IDs, retention, retired flags and turn contexts, prepares and installs
through the real generated logical restore relation, and captures the
actual owned state. User admission advances the same resident semantic
clock using existing logical input deduplication; a side question or
control operation does not advance it. Reset still prepares the detached
empty auxiliary graph. The existing snapshot transaction orders
prepare/install/finish and capture. No checkpoint module is discarded.
Other result/authority state explicitly refuses rather than being
passed through as a mounted owner: this ordinary-text host has no tool
dispatch or file authority, and still does not admit referenced tool
history. This is a data-only slice, not the complete Execution module.

The actual independent 27874658 oracle generates three turns with an
effort change and writes its original sequence-12 checkpoint. The full
encrypted import remains exact; the incomplete roster still refuses
without a provider call or journal change. The complete passive roster
resumes a fourth exchange, closes/restarts and generates a fifth.
Native wire retains the original text history; the actual saved resident
clock advances from 3 to 5 and preserves the old input and turn context
maps, Checklist and empty snapshot-reference state. The private test
explicitly removes the inactive Wizard-reseeded synthetic stub:// endpoint
using the Native offline catalogue command, not by modifying checkpoint
bytes or accepting an unsupported endpoint. The original encrypted
legacy file remains byte-identical. Actual exception-disabled standalone
and focused native driver built; migration fixture and six nearby
dialogue/compact/reset tests passed, and two passive-owner CTests passed
including duplicate semantic input, detached corruption refusal and
nonempty reference refusal. Unsuppressed Memcheck of the actual refused
roster and two successful Native lifecycles shows zero definite, indirect
or possible loss and zero errors in all three processes. The existing
logical-lifetime/restore and snapshot-transaction generated-relation
TLC suites pass, including their expected mutants. No topology changed.
Full active Execution, plugin graph, production run and remaining
source audit/release gates remain open. No deployment or remote CI.


### Native catalogue metadata and generation profile claim

The same native catalogue admitted before provisioning now supplies the
existing MemoryStorage/plugin facade with actual head/provider reads,
frozen/retired/published observations, per-generation provider and embedding
profile, optional swap-index readiness, and one-time profile claim. The
head and provider are captured together. The fixed query enum does not
accept arbitrary SQL; stored profile decoding is isolated to profile
operations and checks that the actual JSON is an object with string/null
values. An absent candidate binding has the existing portable default or
absence behavior. Profile claim uses BEGIN IMMEDIATE, an exact provider
and empty-profile condition, change-count verification, re-observation of
the resulting row, explicit rollback/commit and separate durable extent.
A competing writer or malformed persisted profile refuses. Python only
authors/converts the declared profile DTO and maps the typed receipt, with
the independent portable path retained. The built-in L3 instance consumes
the same already admitted owner. The provider's private lexical/vector
schema, generation swap and archive maintenance are separate.

Actual Portal extension and exception-disabled metadata driver rebuilt.
The first focused run had 195 passes and one test-fixture mismatch (the
pinned portable revision has separate current/active_provider_id reads,
not the later committed_binding API). Corrected only the oracle call;
all 10 metadata cases then passed along with 23 boundary/source cases.
The actual native path was tested with the Python SQL connection method
poisoned. The pinned 27874658 reference checks existing, absent, retired,
frozen, indexing and profile first-claim/conflict cases and persisted
profile bytes. Error tests check missing root, malformed profile,
unexpected trigger effects/rollback, busy writer and read-only refusal.
Seven actual no-exception driver cases passed under Memcheck with no
definite/indirect/possible loss or memory errors. Strict binding and
contract mypy passed. Existing MemoryBackendSwap/Recovery positive and
LateWriter negative TLC cases pass; no new lifecycle topology.
Full resident release and 20 existing production construction sites still
remain. No deployment or remote CI.


### Native Memory generation swap job owner and atomic publication

The Native catalogue now admits the durable swap store before provisioning.
The existing provider-side facade consumes one typed Portal contract for
job create/load/pending/progress save, candidate reservation, transition and
publication. Phase topology comes from the Jacquard MemorySwapPhase
declaration. The actual Native reducer consumes the generated relation
and explicit runtime guards, not a parallel handwritten phase table.
Launch and pre-publication policy queries use the same Native guards.
The durable modification uses one writer transaction, validates the exact
old phase and stable job identity/profile, and publishes the actual returned
job only after commit; a progress save cannot invent a transition.
Existing-schema admission uses a read observation, avoiding competing
unnecessary writer transactions; pending returns one consistent snapshot.

The publication owner rechecks the actual ready row, source head, physical
source fence/cursor and candidate identity, holds the candidate's existing
reader/writer exclusion locks, and updates revision archive/FTS, generation
retirement, head, provider/profile settings, reviewed Dreaming status and
committed job in one catalogue transaction. The committed-state receipt is read back from the actual row before
settling commit, not synthesized by the Python caller.
The provider retains SQLite-specific snapshot/replay, content/embedding
verification, lexical tokenization and sealing before publication; this
change does not claim native orchestration of those effects. The cold
synchronous SQLite calls release the GIL. Actual concurrent fixture runs
revealed transient WAL recovery/read and writer admission contention;
the final implementation allows at most 250 ms at admission, disables
waiting once a writer transaction has begun, and never replays a write.
The existing portable path and its reducer remain independent.

The generated Jacquard model and topology check pass; 2816 exact finite
transition/guard observations match the existing portable reducer,
including all boolean guard combinations and both launch pause values.
The existing MemoryBackendSwap/Recovery TLC positives and LateWriter
negative passed. The actual Portal extension and no-exception
driver rebuilt. 36 actual native and portable swap regressions passed,
including concurrent changes, precommit failure/resume, lost commit
acknowledgement, indexing failure, cancellation, restart, later generation
supersession, and reviewed Dreaming publication. The native job test
poisons the Python SQL/reducer, checks stale saves/illegal transitions,
held and transient writer contention, and read-only schema attachment.
Twelve no-exception publication and catalogue metadata cases ran under
Memcheck on the final drivers with zero definite/indirect/possible loss
or memory errors. An additional 240 focused catalogue, startup,
generation, L3, Dreaming and architecture cases passed (nine existing
croniter deprecation warnings). Strict binding and domain mypy passed.
Full independent resident, provider data effects and release gates remain
open; no production activation or remote CI.

### Native generation data snapshot, replay and content proof

The existing native catalogue admission now retains the complete
generation-data contract. Native swap capture and private candidate
creation use the SQLite backup API after observing the source cursor in
the same read snapshot, with catalogue registration and nonblocking
filesystem reader/writer exclusion. Candidate reservation and backup
commit have separate receipt extents, including failure after reserving
a candidate. Registered candidate files are never overwritten implicitly;
a copied source fence is restored only on the private candidate.
Native delta replay reads the bounded change log in one source snapshot,
admits exactly the six established content tables, copies the affected
rows with fixed field contracts using prepared bindings, verifies each
affected row (including deletion), and publishes the new cursor and
changed document IDs only after the target transaction commits. A
malformed change or an occupied/frozen candidate does not partially
publish the delta. No provider embedding or lexical work is added to
this owner.

The native content proof streams SHA-256 over the original portable
format: table order, physical column order, key order, UTF-8 compact
JSON scalar lexemes and newline delimiters. It preserves Python's
shortest float representation, exponent rules and control escapes, and
refuses unsupported binary/invalid text values rather than changing
their digest. The portable implementation is retained as an independent
oracle. Native Dreaming uses the same backup owner for its explicit
private source.sqlite3 workspace/dry-run export, including same-run
recapture after a source change; this does not reserve a live generation
and refuses a hardlink to the source. Python preserves provider-specific
embedding/lexical work, guard installation/schema preparation and
sealing, while the existing native durable swap owner consumes the
actual data proof. Repository retirement checks now reuse the admitted
catalogue method rather than direct Python catalogue SQL.

Actual Portal extension rebuilt, including a dedicated full-width
Cursor converter. The real native/portable swap fixture poisons all four
legacy Python snapshot/replay/cursor/digest functions on its Native path.
49 focused native data/swap/portable cases passed, including actual
legacy 27874658 digest/snapshot/delta parity, same-run workspace
recapture, frozen-source clone, writer-lock refusal, unknown change-log
rollback, binary digest refusal, online source mutations, lost
publication acknowledgement, restart and Dreaming publication. The
actual exception-disabled driver passed seven Memcheck scenarios with
zero definite/indirect/possible loss and zero errors; 20,009 floating
values also matched the portable JSON lexemes exactly. All nine
existing MemoryBackendSwap/Recovery TLC cases, including lost-delta,
late-write, rollback, early-collection, pause/stale-backend negatives
and recovery witness, passed. An additional 242 targeted startup,
catalogue, generation, L3, Dreaming and architecture cases passed, with
the nine existing croniter deprecation warnings. Strict binding and
contract mypy passed. No new lifecycle topology. No deployment or remote CI.
The complete independent resident and release remain open.


### Native generation seal and active writer fence lifecycle

The retained native catalogue now admits the generation lifecycle
surface. The initial publisher and subsequent candidate sealer use
one native seal implementation: exact candidate exclusion, guard
observation, transactional private change-log clear, integrity and
embedding-space verification, WAL checkpoint and fsync of the file and
generation directories. A failed integrity/space check rolls back the
private change-log clear. The current generation's change log is
preserved. The Python adapter closes its repository handle before
transferring the cold seal operation; it no longer executes a second
SQLite seal transaction.

Maintenance now retains a unique native writer-fence token. It owns
the real reader/writer flock descriptors independently of the old
provider repository, allowing the existing rebind to close that
repository without releasing the source fence. Acquisition reobserves
the registered current head, closes the writable guard and commits,
then publishes the catalogue marker. A definitely rolled-back marker
failure can compensate under the still-held exact writer lease and
head. Unknown commits never receive implicit guard restoration. The
release operation verifies the exact marker/retired state, restores
a non-retired guard only, clears the marker, and settles the real
writer lease. On a failure the durable guard/catalogue/compensation
extents remain separate and the token abandons the physical lease.
The existing native recovery operation is retained from the same
catalogue admission and is used for startup, plugin attachment and
maintenance recovery. Python has no native-path guard/catalogue SQL
or writer-fence acquisition. The provider's existing exclusive
facade boundary still serializes its synchronous calls; normal
repository writer operations and the provider schema/index facet
remain later work. No change to tool or external access authority.

The actual exception-disabled driver and Portal extension rebuilt.
The 99 focused lifecycle/data/swap/first-generation/recovery cases
passed; the actual native repository test poisons Python catalogue
mutation and checks that the writer remains held after repository
close. Driver fault injection checks definite marker refusal with
successful compensation, release clear failure with retained recovery
marker, busy writer, abandoned token, verified seal, invalid
embedding-space rollback and busy candidate reader. Eight Memcheck
scenarios had zero definite/indirect/possible loss and zero memory
errors. The actual generated GenerationFencePhase relation and
bounded guard/marker safety model passed TLC, including expected
marker-first, early-release and retired-writable mutant failures.
The local model describes the ordered effect contract, not a proof of
SQLite internals. A second 248-case focused startup/catalogue/provider,
swap, Dreaming and architecture run passed (including the actual
native-path Python seal/freeze refusal sentinels and nine existing
croniter warnings). Strict binding and domain mypy passed.
Full independent resident, remaining provider lifecycle/archive
and release gates remain open. No deployment or remote CI.

### Native durable generation pins, query-only handle leases and retention

The admitted native catalogue now owns the entire local pin/retention
operation, rather than merely providing the current generation ID to
Python. Pin creation and managed-owner insertion are atomic, repeat
acquisition keeps the original identity, release is idempotent, and
a released workflow cannot reacquire. The C++ transition is obtained
from the generated GenerationPinPhase relation. The portable catalogue
remains a separate oracle. The native facade requires the additional
retention ABI at admission, not at individual requests.

A unique native host data-read token keeps the exact pinned generation's
shared physical lease and the catalogue/generation query-only SQLite
handles alive. It reobserves the live pin after obtaining the lock,
materializes WAL sidecars, and holds no read transaction. Explicit
release closes the database before releasing the reader lease. Busy or
invalid acquire returns a typed failure; abandonment only closes
resources. Existing independent process and read-only access boundaries
are unchanged.

Native collection selects the same published/private retention
candidates as the portable oracle. It additionally protects an
outstanding recovery marker and the physical writer lease as well as
the current/newest-two, active job, durable pin and reader protections.
It retains the catalogue writer transaction while removing only
the exact local generation directory with descriptor-relative operations,
never following a neighbouring symlink or crossing devices. The precise
UTC cutoff uses integer microseconds, including the exact expiry boundary
and timezone offsets. Physical removal, partial change and committed
catalogue marker extent are reported independently; after a confirmed
failed marker transaction, retry fsyncs and reconciles an already absent
directory. No live runtime collection was exercised.

The actual exception-disabled driver and Portal extension were rebuilt.
A 295-case focused selection was exercised: initially 286 passed and nine
maintenance cases could not set up because the shared parametrized fixture
did not import the native-module fixture in that test module. After fixing
the test import all 18 maintenance cases (including the nine previously
unexecuted native variants) passed. The selection included native/portable
pin and retention parity, poisoned Python SQL, sidecar lifetime and expiry,
released-but-held readers, active jobs and fences, busy writer and read
lease, physical removal before refused marker commit, accurate retry,
cutoff precision, pin transaction rollback and reuse of a cleaned token.
Nine pre-existing croniter deprecation warnings remain. A separate 21-case
architecture/source-audit run passed; strict binding and domain mypy
passed. Eight final-build standalone Memcheck scenarios freed all heap
blocks with zero unsuppressed errors, including collection failure/retry
and held writer. `check_generation_pin.py` verified the emitted relation
and bounded GenerationPinSafety model in TLC; early collection with a
pin, early collection with a reader and reacquisition mutants violated
their expected invariants. Existing MemoryBackendSwap, MemorySwapRecovery
and MemorySwapEarlyCollect cases also passed their expected outcomes.
These models cover the stated lifecycle properties, not SQLite internals.

The original-plan source audit still reports 20 Python construction/effect
sites, so this is one completed data owner, not independent Native
Resident completion. Revision archive and tombstone catalogue operations,
remaining provider facets, formal production composition and acceptance
are open. No service activation, push or remote CI.

### Native revision archive and global tombstone catalogue

The Native catalogue now owns tombstone observation/inheritance, revision
snapshots, archive insertion, historical lookup and lexical result selection,
and the atomic forgetting transaction. It reads the registered generation
through a real reader lease and query-only database snapshot instead of
requesting historical SQL rows from the Python repository. Native
history merges archived and pending records by existing identity; Native
archive search preserves the FTS query/rank order, pending term intersection,
deduplication, deletion filtering and original limit semantics. The
existing Jieba tokenizer is still an explicit lexical adapter, not a second
archive owner. The outward provider DTO decodes the selected raw document
and successor fields without losing opaque numeric values.

Flush and swap publication use the same archive writer. The lexical
adapter receives exact native revision rows and returns tokenized text.
Flush/search refuse stale row snapshots; the swap transaction independently
checks the exact unarchived rows while holding the candidate's exclusive
lease before publication. It no longer reads those rows through Python SQL.
An already tombstoned or archived identity is not reinserted; a silent
insert refusal is not an idempotent success without the actual record.

Forgetting computes replacement-ancestry closure (not generic related or
topic links) across both durable sources, atomically inserts tombstones
and removes archive/FTS and Dreaming index/batch entries. It verifies actual
absence on deletion, including a silent trigger refusal. The review
invalidation effect now uses the generated ReviewStatePhase Invalidate
event, clearing drafts, source, authorization and provider receipt text
while incrementing revision. Aggregate Dreaming diagnostics preserve
their exact raw JSON values; the transaction strips other report fields.
Failure rolls all catalogue changes back. Physical provider document
purge remains a separate existing provider action after the tombstone
commit; a private external deletion source supplies only tombstone IDs.
No extension, sidecar, network or permission boundary changed; tests used
private fixture catalogues only.

The actual Portal extension and standalone no-exceptions revision,
review and swap drivers rebuilt. Final 271 focused cases passed (nine
existing croniter deprecation warnings), plus the added standalone
driver test under Memcheck, the review-state CTest, 21 architecture
and source-audit cases, strict binding and domain mypy. Actual review
fixtures now use the Native catalogue in their Native variants, so
invalidation exercises both real owners. Oracle tests preserve English
and Chinese search, zero/negative limits, opaque large numeric JSON,
pending/archived ancestry, idempotence, stale snapshot refusal, external
tombstone inheritance, rollback, and ignored writes. The swap driver
refuses changed revision input even if the job phase otherwise permits
publication. The actual generated ReviewStatePhase relation and
ReviewStateSafety model passed TLC with all eight expected mutants,
including invalidation that retains authorization.

Eight separate unsuppressed standalone revision Memcheck scenarios had
zero definite/indirect/possible loss and zero errors. Seven freed every
heap block; successful review invalidation retained 200 reachable bytes
in the existing two JSON-scanner Lease allocation-pool blocks, reproduced
at exactly the same size in the independent review driver. No suppressions
used and no claim of whole-process leak freedom.

The original-plan source inventory still reports 20 Python construction/
effect sites. The remaining provider/offline publication facets and
actual independent Resident composition/acceptance are not complete.
No activation, push or remote CI.

### Native offline embedding generation publication

The offline embedding-only publication now uses one actual C++ owner.
It acquires the already verified writer-fence token on the source,
excludes the exact private candidate, reobserves the registered current
head and source binding, checks the candidate's declared embedding
profile, and uses the existing canonical digest proof to compare source
and candidate content, references, revisions and mutation/batch receipts
under these leases. It uses the common sealed generation implementation
without a separate Python seal, then atomically updates publication and
retirement, binding/profile and head. The original source pin does not
move. Successful publication retires the physical source guard. Confirmed
non-publication restores that guard; uncertain catalogue extent or
incomplete cleanup deliberately retains explicit abandoned-fence evidence.
The receipt distinguishes seal, catalogue publication and both fence
settlements, including a committed publication with refused cleanup.

The actual offline memory CLI now selects its storage owner once under
the existing runtime lease. Native ABI admission failures refuse; a
native storage is forwarded to start/resume/configuration rather than
recreated as a portable business owner. The upgrade helper also retains
the storage instance supplied by its caller. The independently portable
CLI/fixture remains an oracle. Provider-specific index/vector construction,
coverage and self-retrieval remain the existing provider facet.

The actual Portal extension and exception-disabled standalone reindex
driver rebuilt. A 21-case initial focused run passed, including the real
offline CLI with native admission, synthetic embedding fixture and a
committed publication whose fence-clear was refused. Resume recovers the
exact old fence and configures without publishing a second time. A wider
targeted run passed 227 cases; the dynamic-access inventory check failed
on 30 existing unreviewed sites. An independent git archive of the exact
predecessor f8680762 has the identical set of 30 sites, so this change
adds no dynamic-access debt. That gate remains open rather than being
rebased or suppressed. Four further no-exception driver cases passed with
Memcheck; seven separately logged standalone scenarios (publication,
content/revision/profile mismatch, busy candidate, rollback and committed
release failure) freed all heap blocks with zero unsuppressed errors.
Generated GenerationFencePhase relation, bounded fence safety and three
expected mutants passed actual TLC; the existing MemoryBackendSwap,
MemorySwapRecovery and MemorySwapEarlyCollect cases passed their expected
outcomes. The reindex owner uses the existing fence state machine and one
catalogue transaction, not a new topology. Strict new binding and domain
mypy passed.

The independent Native production composition remains open (the 20
known old construction/effect sites are not resolved by data-only migration).
Do not publish the incomplete graph. No deployment, push or remote CI.

### Native host Memory inspection and one full configuration port

The independent ordinary-human host now composes an actual Memory
inspection owner with its other Native domains. An FF lane receives an
owning scoped directory descriptor from the held host lease and the
admitted configuration value. It performs the existing native committed
catalogue/generation SQLite snapshot and reader-lease observation off the
human-facing libuv lane. The roster query observes only the committed
binding, without reading generation data or migration diagnostics.
The typed asynchronous transport reuses the existing generated journal
slot; after exact join the host presents the owning value. It physically
joins the storage producer before releasing the root lease.

Both the existing local configuration protocol and actual native CLI
now reach that owner for memory.providers and memory.inspect. A busy
runtime is an instruction to query its owner; failure does not fall
back to offline storage. The existing portable CLI reaches the same
local protocol. This graph has no mounted embedding/plugin provider:
the returned inventory is explicitly resident storage, read-only and
not mounted; the committed provider is distinct from the null active
provider. No provider health, plugin, tool or external authority has
been invented. A public migration value beyond the bounded local
presentation domain refuses rather than rounds; the roster remains
independent of such an unrelated diagnostic.

A real in-flight composition defect was exposed by this wiring:
HumanDialogueSession previously installed its own narrower
ConfigurationPort for scoped joins, so a domain mounted only in
HumanDialogueHost could be reached when idle but not during generation.
The actual host now supplies its full port throughout the scoped
human operation, preserving the existing session-level prohibition
on reentrant configuration writes. Direct session fixtures may retain
their standalone port, but the actual host does not use that partial
path. All borrows remain synchronous on the native owner thread.

The actual exception-disabled standalone image and lane driver rebuilt.
51 focused L3/configuration CLI cases and 12 independent actual dialogue
modes passed. The held-stream integration exercises both native and
independent legacy CLI clients against the actual Native server, a
busy physical reader lock, updated inventory during the held provider
stream, roster independence, out-of-range migration refusal, unchanged
cache-write admission, and successful subsequent compact/close.
The standalone lane exercises exact ticket, busy submit/close, stale
join, physical failure join and root release with no data change.
It retains the FF transport on a stable owner whose callbacks are
physically joined; business job inputs/outputs are owning values.

Unsuppressed Memcheck on the actual held-stream native socket/compact/
shutdown process: zero definite/indirect/possible loss and zero errors,
3,532 still-reachable bytes in the Lease/loader/timezone
allocation paths. The independent native lane process had three standard
FDs only at exit, zero lost bytes/errors and the 200-byte JSON scanner
Lease pool also observed before in the independent review driver.
The existing generated journal-slot relation and safety, human session,
local socket/outbox, configuration-identity and other dialogue lifecycle
suites passed their actual TLC checks (including expected mutants); no
new standalone lifecycle topology was introduced. No suppressions were
added. This is targeted native lifecycle evidence, not the complete
production graph release gate. The original source
audit against the actual binary still reports 20 old Python
construction/effect sites and no advertised production run. No
activation, push or remote CI.

### Actual native configuration-domain roster and retirement

The real HumanDialogueHost now builds one complete configuration directory
from the native Identity, Control, Model and Memory service declarations,
after the actual domain startup joins. The existing ModuleRoster and
PortRoster own exact module generations, names, contract identities and
payload tokens. The closed configuration wire declaration is shared by
the local protocol and this directory. No missing or duplicate route
declaration can publish a partial ready host. The server no longer chooses
a business handler from an ad hoc configuration command branch; it admits
an exact route and dispatches to the bound domain. Domain-specific typed
requests still reach their existing owner APIs.

Each admitted invocation owns a move-only directory/module/work/binding
lease. The underlying generated ModuleBackground relation keeps that
actual module generation live through the scoped configuration join.
A stale, foreign-directory or moved-from token cannot settle another
operation. During a human stream the same full configuration port
remains reachable; new human admission cannot enter over an outstanding
configuration call.

The host now checks configuration work and the actual DialogueOwner's
existing close guard before withdrawing any domain, rather than closing
a session and only then discovering an outstanding side/control receipt.
The precise reentrant configuration-close refusal leaves all routes
admitted. When the whole graph can stop, configuration retirement and
withdrawal precede the physical domain joins and root lease release.
A failed physical close does not reopen ingress. This is the actual
native human configuration facet composition, not a synthetic tool
authority or a claim of the missing plugin/production Resident graph.

The actual exception-disabled standalone image, dialogue driver and
new configuration directory driver rebuilt. Three owner CTests passed,
51 focused native L3/configuration cases passed, 41 roster/source-audit
cases passed with the actual extension (rerunning the initially skipped
native variants), and 13 nearby independent dialogue modes passed.
The actual host driver reenters close during an admitted settings
receipt and confirms both the typed retirement refusal and a different
still-bound configuration query. The direct driver covers duplicate
and incomplete declarations, foreign threads/directories, moved tokens,
busy retirement, exact join and idempotent close.

Generated ModuleName/ModuleBackground/PortName relation and safety
checks all passed actual TLC with their expected mutants. The additional
bounded composition guard model (not another C++ machine) passed;
partial publication, early retirement and wrong-directory settlement
mutants each violated the intended invariant. Unsuppressed Memcheck:
the direct driver freed all heap blocks and held only 3 standard FDs at
exit; the actual native held-stream and reentrant host lifecycles had
zero definite/indirect/possible loss and zero errors, with 3,532 and
2,548 still-reachable bytes respectively in the native dependency/
Lease allocation paths. No suppression or whole-process leak-free
claim. The source audit against the actual binary still reports the 20
old Python construction/effect sites; production run remains absent.
No deployment, push or remote CI.

### Actual native human pending-control ownership

The independent HumanDialogueSession no longer uses two separate
optional confirmation flags as its admission authority. It now publishes
one scoped draft into the existing native PendingControls registry,
retaining only the detached domain ticket/request id and exact registry
token. Direct selection enters the generated Think/BeginModel relation;
compact advice requires ConfirmCompact before BeginModel, and reset uses
Waiting/BeginGeneric. Entry consumes and retires the exact draft before
calling the actual domain. The existing consuming-session relation
prevents recursive human entry during the domain join. This does not
change the Model or Memory Owner's own admission/commit guarantees.
The domain retains its existing clock and durable-state checks (including
the actual 60-second reset permit); the session does not invent another
expiry policy. Scope change, unrelated input, replacement and close
retire the corresponding draft. Failure receipts retain the typed
PendingCode rather than silently treating a failed transition as no draft.

Verification against the actual rebuilt exception-disabled standalone
binary in the private bootstrap build: 20 actual native dialogue/host
cases passed (including model/think, compact handoff, reset, cross-scope
socket and refresh), 45 focused control/lexer/transaction/registry
cases passed using the existing live binding, 4 native CTests passed.
The native session driver now covers repeated reset offers, wrong
request ids, model/reset displacement, cross-scope refusal, consumed
confirmations and close with a real outstanding draft. Ran
check_execution_registry.py with pinned Jacquard and TLC: 8 positive
models and 9 expected mutant counterexamples, including the existing
generated PendingControlPhase and PendingControlSafety, with relation
conformance. No new state topology. Three actual host/session Memcheck
cases passed, four native process runs with zero definite, indirect or
possible loss and zero errors; still-reachable dependency allocations
528 or 2,548 bytes. No suppression. The source audit still reports
20 old production construction/effect sites and no production run.
No deployment, push or remote CI.

### Retire the mixed native public launch path

The public `pal.main:main` entry now separates the cold `run` argument
parser from all CLI/business module assembly. Native intent is determined
without loading the transitional extension, and hands off through execv
to the independent executable's fixed installation-prefix path. It
neither constructs a mixed profile nor enters Python foreground/asyncio
business ownership. Missing executable and incomplete artifact are
explicit refusals. The native binary explicitly rejects production
`run` before opening any runtime state; it still does not advertise an
implemented run command. The portable legacy route remains explicit
(`--python-core` or a portable installation), and the transitional
mixed host is exercised only through the private comparison runner.

Rebuilt the real exception-disabled bootstrap executable. The public
launch integration tests install actual NativeBootstrap artifacts in
private prefixes, enter the real CLI in isolated fresh interpreters,
verify only the launcher/CLI path modules have been imported before
execv (no extension or Python business owner), and check explicit and
default Native intent refuse the incomplete graph without modifying
the runtime directory. A live local-dialogue bundle regression also
passes, confirming the experimental entry remains available independently.
3 focused actual bundle/launcher tests and 3 bootstrap CTests passed.
41 focused CLI/architecture/source audit tests passed. The explicit
transitional private launch and pinned independent legacy ordinary-text
loopback observations agree (existing checked live extension, current
development Python sources; not final coherent build provenance).
The actual source audit reports 18 remaining old construction/effect
sites (down from 20), no changed/missing probes, and
`resident_run_advertised=false`. The explicit legacy construction site
remains inventoried until the final separate-branch removal. This is
only retirement of an incorrect production selection path, not
completion of the independent graph. No deployment, push or remote CI.

### Actual local-human channel hub composition

The independent local socket host now links the reusable
`pal_native_local_channel` library. Its real Human listener publishes
one exact generation through the existing native HubDirectory and
Jacquard hub/publication relations. Discovery precedes actual physical
setup; RegisterTransport/Publish follow successful setup and an empty
initial outbox. Ingress and presentation observe the exact committed
generation without copying its identity row. The existing libuv
framing, per-peer reply correlation, outbox and separate closed
configuration socket remain unchanged.

Close withdraws publication before joining physical handles. Only a
successful physical close permits the existing logical detach/remove
edges and generation erasure. A failed physical or unsettled-delivery
join retains a typed failure and refuses admission/repeated clean-close
claims. Setup refusal on an occupied path never publishes or removes
that path. No new transport or execution capability.

The actual independent library and driver were rebuilt with exception
disabled and Lease checks. Three CTests passed (new real local hub,
common hub directory, relocated bundle); the local driver exercises
real AF_UNIX input/reply receipt, stale route refusal, foreign owner
refusal, bind collision and unresolved output teardown. Nine actual
socket/mailbox/control focused cases passed. Fifty channel buffer,
hub, route and bundle regressions passed (existing mixed binding
parity plus actual native bundle). Re-ran the generated ChannelHub
relations and TLC: five positive models and twelve expected mutant
counterexamples, including the new bounded physical-composition guard
model (54 distinct states) and four specific guard mutants. It abstracts
physical facts rather than claiming proof of OS behavior.

Final direct driver Memcheck freed every allocation, held only the
three standard FDs, and had zero memory errors. Two actual rebuilt
socket process Memcheck cases (stream failure and interrupt) had zero
definite, indirect or possible losses, zero errors and 2,548 bytes
still reachable in dependency allocations. No suppressions. The
source audit still reports 18 old production/legacy construction
and effect sites and no implemented production run. This closes the
local physical hub slice, not the complete plugin/channel graph.
No deployment, push or remote CI.

### Separate actual ordinary preparation from provider submission

The independent ordinary human owner now returns an exact
`DialoguePrepared` receipt after joining the actual read-only ModelHost
preparation and binding the immutable request. No generation is
submitted by this return. The existing owner retains the bound opening;
`submit(ticket)` is the sole ordinary generation-admission operation
from the new Jacquard Prepared state. It consumes the exact session,
operation and sequence receipt once, checks current History selection,
and transfers the owning request values to the actual FF model lane.
There is no generic metadata admission or new model strategy in this
boundary. Prepared interruption closes without sending; explicit
clarification consumes the old receipt and issues only a new read-only
measurement of the changed R. An old/foreign/wrong-operation/reused
receipt cannot submit or stop a successor. The real CLI/socket consumer
now observes and consumes this distinct preparation, and it can latch
already-buffered human control at the boundary. Side-only generation
retains its independent existing contract.

The actual rebuilt exception-disabled, Lease-checked native dialogue
and side-question suites passed 57/57. Its real provider fixture checks
unchanged request count when cancelling **after** preparation, fresh
preparation and exact one-use consumption after clarification, and
ordinary continuation after refused/stale operations. All ten actual
four-shape stream cases passed. Re-ran the separate pinned legacy
ordinary dialogue oracle: 8 passed, 1 intentionally skipped explicit
benchmark; corrected the old fixture's expectation from commit
295e0120, which declared fourth/fifth answers for migration but
incorrectly expected them in the three-question ordinary cases.
The correction derives expected replies from the actual sent human
lines; all original wire/settings/restore assertions then ran and
passed. Five focused native CTests passed.

Regenerated DialoguePhase from Jacquard, extended the exact permit
guards in DialogueSafety and the parallel/fixed-cut composition models.
Full affected check_dialogue.py run: 29 safe models, 93 expected
mutant counterexamples, including exact preparation identity, stale R
and open-after-stop. Runtime guards remain independently tested.
Two actual native process Memcheck cases passed with zero definite,
indirect or possible loss and zero memory errors; 656 and 2,548
still-reachable dependency bytes respectively, no suppression.
Source audit remains 18 old construction/effect sites and no production
run. This is the actual preflight/submit portion of the common Turn
effect boundary; the remaining direct TurnProgram effects and full
graph gates are still open. No deployment, push or remote CI.

### Separate actual model draft acceptance from ordinary record closure

After the real ModelHost stream has physically joined, an ordinary
text-only round now returns an exact private `DialogueDraft` ticket.
The actual History mutation is a separate `accept(ticket)` operation.
Only its successful publication transfers the immutable accepted answer
in `DialogueCloseReady`. Before that publication, an explicit stop can
discard the draft without inventing a provider rollback; after it, the
same answer cannot be cancelled or accepted again. Both accepted and
failed/cancelled rounds use the exact `close_turn(ticket)` operation to
close the active record, promote the prefix and admit the FF journal
save. The save still returns its real independently joined storage
receipt. Typed terminal diagnostics retain the actual `history_accepted`
fact even on later persistence/closure failure. The actual human
consumer uses these boundaries, not an additional parallel owner or a
compatibility selection.

Actual native driver coverage now observes the authenticated durable
head unchanged both after model join and after RAM acceptance but
before closure/save. It tests foreign, stale, wrong-operation and
duplicate draft/close receipts, rejects interrupt after acceptance,
and explicitly stops a physically joined draft before acceptance.
The local provider fixture proves the discarded staged response never
enters subsequent wire history, while the provider submission extent
remains submitted. Persistence conflict retains actual accepted RAM
evidence. The rebuilt exception-disabled, Lease-checked dialogue and
side suites passed 57/57, four-shape stream and independent pinned
legacy oracle 18 passed with one intentionally skipped performance
benchmark. Five focused CTests passed.

Regenerated and checked DialoguePhase and extended the exact domain
receipt, private draft/acceptance, closure and parallel-side guards.
Full affected check_dialogue.py: 29 safe models, 94 expected mutant
counterexamples, including newly separated draft-after-join and
accept-after-stop checks. DialogueSafety explored 6,239 distinct
states under its increased finite ticket bound; runtime I/O and
payload assertions remain separate. Three actual native Memcheck
cases (failures, storage conflict, host) had zero definite, indirect
or possible loss and zero errors; still-reachable dependency bytes
896, 528, 2,548 respectively. Source audit remains 18 old
construction/effect sites and no implemented production run. This
separates actual Generate/Accept/Close effect boundaries; common
Resident TurnProgram integration and complete graph remain open.
No deployment, push or remote CI.

### Publish the real opening before ordinary preflight

The actual dialogue owner now publishes the user's RAM record and advances
the passive logical clock before returning an exact, private
`DialogueOpened` ticket. A separate `preflight(ticket)` consumes that
ticket and enters prompt preparation and measurement. The human consumer
uses this same boundary: a buffered status or interrupt can be handled
before preparation, a clarification is admitted there, and stop closes
the actual record without prompt work or provider submission. Foreign,
stale, duplicate and wrong-operation tickets are rejected. The actual
cold-cancel fixture closes/saves the record, then completes another
turn without an extra provider request.

Rebuilt native dialogue/side suites: 57 passed; independent pinned
legacy oracle and four-shape stream suites: 18 passed, one intentionally
skipped benchmark. Five focused CTests passed. Generated DialoguePhase
relation and full affected TLC: 29 safe models, 95 expected mutant
counterexamples including preflight after stop. Two actual native
Memcheck cases passed with zero definite, indirect or possible losses
and zero memory errors (896 and 2,548 still-reachable bytes).
Source audit remains at 18 legacy construction/effect sites, with no
production run enabled. The opening receipt attests RAM publication,
not checkpoint durability; the common persistent Resident Open,
SealRound and Reply/CloseTurn ordering must still be implemented against
actual storage receipts before direct TurnProgram composition.
No deployment, push or remote CI.

### Join a real persistent admission point before preflight

The native ordinary owner now exposes `checkpoint_opening(ticket)` as
the actual persistent Open operation after RAM publication. It captures
active history/cut and passive owner state via the existing
MemoryCheckpoint FF journal lane with stage `admission`. The exact
opening credit is consumed before admission; the real join returns a new
one-use opening credit and a typed saved or degraded result with the
original failure evidence. A local refusal cannot create a wait; the
settled state cannot checkpoint admission again. A stop during the
physical save is latched and observed only after joining, before prompt
work or model submission.

Three new real private-owner fixtures verify active L1 cold decoding at
the saved admission sequence, exact foreign/stale/pending rejection,
an independent writer conflict with authentic degraded evidence,
stop-before-preflight (zero model requests), and successful continuation
with clarification after the join (one model request and a later closure
checkpoint). Six focused actual dialogue tests and the three active
restore/passive owner CTests passed on the rebuilt exception-disabled
candidate. The three new cases each passed unsuppressed Valgrind Memcheck
with zero definite, indirect or possible loss and zero memory-access
errors (528 still-reachable bytes apiece). Full affected generated
relation/TLC checks: 29 safe models and 95 expected mutant
counterexamples; DialogueSafety explored 10,365 distinct states.
The common persistent Resident effect still needs to consume this
operation; the independent human fixture retains its closure-only
driver. Separate SealRound checkpoint, actual Reply/CloseTurn order,
and direct common TurnProgram graph composition remain open. No
deployment, push or remote CI.

### Seal accepted ordinary rounds with a real journal point

An exact accepted close-ready ticket can now be consumed by
`seal_round(ticket)`. The native owner reuses the same active-record /
passive-state point-save path with stage `round`; after the real FF
journal join, a fresh close-ready ticket carries the exact same sealed
answer and a typed saved/degraded point. The accepted record is still
active, not closed or promoted, during and after this operation.
Foreign, repeated and wrong-operation credits cannot close or reseal
the record. A failed or cancelled unaccepted draft cannot seal.
A physical storage conflict preserves both actual accepted RAM evidence
and the failed save evidence instead of reporting a false success.

The actual driver now observes authenticated sequence 1 containing
only admission, sequence 2 containing the accepted assistant text in
active L1, and sequence 3 containing the separate closed record.
A second fixture forces an independent writer conflict at the round
point; neither round nor later closure reports false durability.
Seven targeted native dialogue tests and three CTests passed on the
rebuilt candidate. Both successful and conflicting round fixtures
passed unsuppressed Memcheck with zero definite, indirect or possible
loss and zero errors. Full affected generated relation/TLC checks:
29 safe models and 96 expected mutant counterexamples, including
round-save without acceptance; DialogueSafety explored 14,271 distinct
states. The actual channel Reply receipt and common Resident composition
still need wiring. The newly exposed active admission/round checkpoints
also make native restart-interrupted closure a mandatory before-cutover
gate: currently the independent dialogue startup refuses active history
rather than repairing it, although active records decode correctly.
No deployment, push or remote CI.

### Recover active durable admission/round records before reopening ingress

The normal detached native cold restore now interrupts active records
through the typed History close operation using the restart reason.
It validates the passive owners first, preserves accepted messages,
promotes the closed prefix, and submits one real `restart_recovery`
checkpoint. After the actual save joins with its new sequence, it
reconciles archive membership against that exact new authenticated
head. The old active checkpoint cannot authorize archive membership.
Ready is published only after both operations join; uncertain or
stale failure faults startup without an automatic retry. No restored
model submission, draft or tool continuation is replayed. An already
closed recovered record needs no second repair save.

The actual private driver now forks a producer that abruptly exits
after either the admission point or joined accepted round point. The
separate recovery process proves the authentic interrupted record,
byte-equivalent accepted message IR, and subsequent successful model
round. Provider capture confirms one request after admission-only
crash and two total after round crash, with prior accepted text
retained only in the latter case. A separate independent writer
conflict between the physical restore read and repair write verifies
startup faults, with the newer authenticated record untouched.
The active CTest observes the generated recovery-save and reconcile
waits, rejects ingress while starting, and verifies idempotent reopen.
Seven targeted native dialogue tests and three CTests passed; two
gracefully joined recovery/conflict Memchecks report zero definite,
indirect or possible loss, zero errors, 528 still-reachable bytes
each. Abrupt exit fixtures intentionally do not undergo graceful
process leak assertions. Full affected generated relation and TLC:
29 safe models, 98 expected mutant counterexamples, including
reconciliation without recovery save and premature Ready.
The direct common Resident TurnProgram and actual Reply/CloseTurn
adapter remain outstanding; no deployment, push or remote CI.

### Drive actual ordinary text domain effects through common Resident

Added the real native `DialogueTextEffects` EffectPort, owned and
attached on the existing Resident FF/libuv owner loop with a transferred
already-restored DialogueOwner. The ordinary common TurnProgram now
actually drives Open (authenticated admission point), Preflight,
Generate (physical joined draft), Accept, SealRound (authenticated
round point), Reply (local sink acceptance), and CloseTurn (independent
memory/point receipt). Each outer ticket is monotonic and lease-bound;
the native domain tickets remain one-use. No whole-dialogue effect,
Python bridge, or alternative reducer is invoked. Model/journal FDs
are watched on the same resident loop without nested turn waiting.
The CloseTurn intent is applied to the actual History operation,
including interrupt after already accepted content. Unsupported
non-text operations do not acquire another route.

The direct private common Resident fixture uses real model requests
and real encrypted journal points, with an owner-local test outbox.
It proves the durable active answer before Reply, then the separate
closure point, actual opening binding, one known local refusal with
accepted History retained, a physical 429 with submitted extent, a
successful successor, and a pre-opening refusal with not-applied
extent. Five common turn leases produce four requests, three outbox
offers/two accepted replies and eleven durable sequence increments.
The provider request after the failure retains prior accepted text.
The first Memcheck exposed a real DSO-lifetime error from retaining
provider diagnostic frame ownership across model shutdown. The final
channel contract transfers detached text and concrete diagnostic
values (including model kind/submission/HTTP and storage facts), not
model-owned response/diagnostic-frame pins. Residual domain pins are
released on their owner before shutdown. The final unsuppressed
five-turn Memcheck has zero definite, indirect or possible loss and
zero errors (656 still-reachable dependency bytes).

Actual rebuilt exception-disabled adapter: 10 targeted dialogue
tests plus five CTests (including native Resident, local hub and
recovery) passed. Full affected dialogue relation/TLC: 30 safe models
and 101 expected mutant counterexamples, including the new composed
generated TurnProgram/Dialogue relation with wrong ticket, early
Reply and early Release mutations. Independent TurnProgram checks:
7 safe models and 18 expected mutant counterexamples.
Source audit still explicitly refuses the cutover (18 legacy
construction/effect sites, six remaining acceptance gates).
The actual existing private human socket and host still need to use
this common effect port rather than their independent dialogue driver;
the full business graph and release gates remain open. No deployment,
push or remote CI.

### Retire actual local socket owners without nested libuv execution

Actual peer retirement used to synchronously run the same libuv loop
from `LocalFramedSocket::retire`, including during ordinary EOF and
failed output handling. That path cannot be composed inside the
common Resident callback. The same physical ingress, outbox, peer
and listener owners now split close admission from actual join.
The retired peer remains uniquely owned in its bounded original slot
until both ingress/outbox physical callbacks join; only then is its
fd released and the slot reusable. No peer-retirement hot path calls
`uv_run`. The logical local hub withdraws publication first and
returns a pending `LocalHubCloseReceipt` until the physical
listener/peers join, then performs the existing generated hub
retirement. A failure stays explicit across repeated observation.
The configuration transport shares the same physical contract.
Standalone synchronous wrappers remain only for detached callers;
the common loop must use begin/poll with close wake notification.

The real local hub driver now observes EOF/peer retirement inside an
actual libuv check callback (rejects nested reentrancy), successive
client scopes, and listener close initiated from an actual async
callback with pending logical Transitioning and live physical
transport. It proves final retirement only on joined handles,
and pending output remains a failed retirement with no false success.
Rebuilt actual native socket/stream/interrupt/mailbox/configuration
and direct Resident regressions: 10 passed; native Resident and local
hub CTests passed. Unsuppressed local hub Memcheck freed all heap
blocks, left exactly three standard fds and reported zero errors;
the real private CLI socket Memcheck had zero definite, indirect
or possible loss and zero errors (2,676 still-reachable dependency
bytes). Full affected TLC: 31 safe models, 105 expected mutant
counterexamples, including a new composed ingress/outbox/listener
retirement model which detects early input join, early output join,
premature slot reuse and premature hub retirement.
This removes a concrete shared-loop correctness blocker; the actual
human host/socket still must be composed with the common
`DialogueTextEffects` port. No deployment, push or remote CI.

### Compose the actual Human Host and physical local socket with Resident

Added the private `dialogue-resident-socket` native command. Its
actual HumanDialogueHost startup composes the existing root guard,
identity, persisted catalogue/settings, memory checkpoint and
configuration owners on the common Resident thread. Ordinary text
recipe extraction is shared with the existing HumanDialogueSession.
An exact host loan transfers the unique native DialogueOwner into
DialogueTextEffects; the host cannot withdraw its root guard while
the loan remains outstanding. Only the one common TurnProgram drives
ordinary generation. A local owner-loop capability submits human
text/interrupt and observes the common view, not a general event or
tool-dispatch interface.

The real LocalHumanSocket uses its existing AF_UNIX framing, hub,
per-peer outbox and asynchronous retirement. It owns the exact
opaque route, detaches text at Reply, and consumes actual CloseTurn
settlement for unanswered routes. A known failure produces a safe
structured diagnostic (including submitted extent and HTTP 429);
interruption produces the actual interrupted terminal without
publishing the discarded draft. The generated channel lifecycle
stops admission and drains actual physical delivery callbacks before
joining the socket and returning the exact host loan. The host
releases the runtime lock only then.

Actual private CLI dogfood uses two real SocketSession peers with
overlapping external request IDs, blocks the first real model
request to interrupt at the native boundary, then runs a success,
a physical 429, a refused unsupported slash and a successor. The
second independent process cold-restores sequence 10 and successfully
generates again with the preserved answers; the discarded response
never reaches the provider history. Both processes quit via actual
socket and release their physical socket/root guard. Rebuilt
focused host/socket/Resident regressions: 14 passed plus five CTests;
latest diagnostic-focused rerun: 3 passed. Two actual private
common-host process Memchecks: zero definite, indirect or possible
loss and zero errors, 2,676 still-reachable dependency bytes each.
Full affected generated relation/TLC: 33 safe models and 110
expected counterexamples, including exact route, duplicate terminal,
offer-after-stop, close-before-output, and early root retirement.

The private ordinary candidate is explicit and requires a committed
selected model. It does not yet expose model/think/compact and other
native control transactions, configuration socket, side questions,
preview or full extension graph. Existing independent dialogue
diagnostics remain only as comparison paths; the source gate still
refuses release (18 old construction/effect sites, six remaining
acceptance gates), and production run is not admitted.
No deployment, push or remote CI.

### Shared native catalogue control receipt boundary

Extracted the existing actual human model-list, target-effort read,
current-effort read and effort-commit request preparation and terminal
receipt interpretation into owning typed values. The existing session
uses precisely these operations, not a second implementation. Each
operation can now be split at the existing DialogueWait boundary for a
future common-loop caller. Storage extent, target identity, refusals
and fault evidence retain their prior semantics. No change to the
generated lifecycle topology or provider strategy. The common socket
does not yet admit these controls; asynchronous admission and shutdown
join remain to be wired before claiming their cutover.

Rebuilt pal-native and native_dialogue_driver; eight focused dialogue
regressions passed, including real model switching, effort changes,
unselected startup, catalogue refresh, common socket generation and
the additional model catalogue / target effort / unknown endpoint
checks. No full gate, deployment or push.

### Native catalogue and thinking controls on the common owner loop

The private common Resident socket now runs actual model catalogue list,
target effort read, current effort read and effort commit against the
same restored DialogueOwner/model settings owner. The closed typed
catalogue request family shares the existing human controller's request
and receipt decoder; there is no Python call, second settings owner,
or nested event loop. The local socket keeps exactly one opaque route
until the control receipt is interpreted by the existing presentation
adapter. Slash commands never become model messages. Effort commits
do not change catalogue binding or prompt history: subsequent model
preflight resolves the owner's persisted setting.

On shutdown, ingress quiesces before physical detach; an admitted
catalogue receipt and its local output complete before model/socket
retirement and root-guard release. A watch failure carries a typed
uncertain-extent fault rather than an invented successful commit.
The generated channel and dialogue relations are unchanged; the
channel safety model now distinguishes text and control receipts,
including a control still outstanding at Stop. Focused generated
relation conformance and TLC: two safe models, seven expected mutant
counterexamples (including ordinary reply to control and premature
control retirement).

Actual two-process private socket acceptance covers model listing,
target effort, missing endpoint, invalid level, off → high → low,
unchanged frozen message prefix, a physical 429, restart with low,
and a real SQLite writer contention during effort commit. A separate
peer observes maintenance while the owner remains responsive; SIGTERM
during that admitted commit drains its terminal receipt and persists
the new effort before closing the process. No control reaches the
provider or increments ordinary generation count. Ten focused tests
passed, plus the prefix-specific rerun. Both actual host Memchecks:
zero definite, indirect or possible loss, zero errors, 2,676 bytes
still reachable in dependencies per process.

Still missing on this common socket: model selection/confirmation and
refresh transactions, compact/reset, configuration and side/preview,
other production composition gates. No deployment/push or remote CI.

### Model selection and portable handoff on the common Resident

Model list and think now use the retained host HumanDialogueSession's
actual command registry under the exact graph loan. The same controller
prepares target advice, publishes a human-scope-bound, one-use permit,
and interprets the actual selection receipt. Ordinary input or another
human scope retires the draft. The target route, switch advice, direct
or portable confirmation, and current route rebinding use the single
existing DialogueOwner/model lane; no synchronous model join, second
settings authority or model-visible slash string. The effect adapter
holds the entire control transaction through all receipt continuations.
It replaces the ordinary recipe only with a newly observed committed
binding, preserves known-not-applied failure semantics, and drops the
recipe on uncertain publication or failed rebind (while preserving
committed selection evidence).

HumanResidentControlPhase is generated from Jacquard. Its companion
TLC guards model scope, one-use permit, no stale ordinary recipe,
shutdown admission and no ordinary turn during a control. Relation
conformance plus two safe models and four expected mutant
counterexamples pass. The focused checker now also accepts
`--resident-control-only`; normal full checking includes these models.

Actual socket tests cover two peers with overlapping external IDs,
cross-peer and repeated refused confirmation, a compatible direct
switch from high effort to a different selected endpoint at low
effort, continued generation/frozen history prefix, and restored
selection after restart. The existing settings-writer shutdown test
still holds the real SQLite effort writer and joins its exact receipt.
A separate real socket fixture uses incompatible service origins,
obtains compact-required advice, and explicitly confirms a portable
checkpoint on the old endpoint. Its provider is held at the actual
HTTP request while a separate peer observes pending maintenance and
SIGTERM requests shutdown. After release, the compaction, selection,
and subsequent recipe-binding receipts must join before physical
close. A successor process restores the selected model and checkpoint
and generates using the actual compacted history on the new URL.

Eleven focused regressions pass, plus the multi-receipt shutdown
rerun. The final four actual native process Memchecks report zero
definite, indirect or possible loss and zero memory access errors
(2,676 to 3,532 bytes reachable in dependency caches).

Persisted identity portable handoff is not yet admitted on the common
socket: its asynchronous profile read still needs integration. The
explicit compact/reset/refresh, unselected startup, configuration
socket, preview, side question and remaining production gates are
not claimed complete. No deployment, remote CI or push.

### Persisted Identity and explicit compact on the common Resident

The retained native Identity ReadLane now participates in one
reserved human control transaction. Profile submission begins only
after the effect reservation, using its exact owned read ticket and
physical wake fd on the same common loop. No nested uv loop or
blocking join on the ordinary/profile hot path. An invalid profile or
receipt failure emits safe typed storage/transport evidence without
submitting a provider request or changing the committed epoch.
The actual Identity owner is still on its own FF read-only lane.

Both explicit `/compact [timezone]` and compact-required human
model confirmation use that same validated successor prompt.
The source projection keeps its frozen identity until the actual
compact install/checkpoint/reconcile receipts join. The common
controller then queries the actual current route and replaces its
recipe. A healthy uninstalled compact/handoff failure retains the
old recipe. If compact has committed but selection is refused with
known not-applied extent, rebind the committed epoch while reporting
the selection failure; an uncertain or partial publication drops the
recipe rather than silently continuing. The existing synchronous
diagnostic shares profile projection, compact and selection terminal
interpretation.

Generated HumanResidentControlPhase now includes Profile and Compact
states. HumanResidentProfileSafety checks exact profile receipt,
validation before submission, no epoch mutation on bad profile, fresh
or explicitly unavailable recipe, and no close before the pending
profile joins. Updated generated relation conformance and TLC:
three safe models and eight expected mutant counterexamples.

The actual private persisted-profile socket fixture covers empty
compact refusal, malformed stored identity, healthy rejected compact
candidate and continued old frozen prompt, explicit compact success
and updated persona visibility, failed identity during portable
confirmation (permit retired), rejected handoff candidate and
continued source generation, successful portable compact with later
persona while SIGTERM waits for the actual provider receipt, and a
successor process restoring the new selected model, epoch and
compacted history. Commands and rejected bodies never enter the
ordinary prompt. Fourteen focused tests passed and the final common
socket rerun passed all three fixtures. Final persisted-profile two-process
Memcheck: zero definite, indirect or possible loss and zero errors;
2,676/3,532 reachable dependency bytes.

Remaining common-loop work includes reset, catalogue refresh,
unselected startup, side question, stream preview and configuration
socket; production composition gates remain open. No production
activation, push or remote CI.

### Reset and authentic absent model selection on the common Resident

An actual admitted host graph may now have a committed absent model
selection. Its catalogue generation is independent of the optional
ordinary recipe. Until the user confirms a real selected model, the
Open effect returns a typed no-active-model refusal with no History
record/provider request; there is no default model or Python route.

The common controller now supports reset offers, exact scope and
one-use human confirmation, renewal of the same live offer, explicit
domain permit retirement, and asynchronous validation of the next cold
identity. The actual reset Storage checkpoint, passive module
replacement and archive reconciliation join before new-epoch recipe
binding. An invalid profile consumes the human permit and joins the
domain permit cancellation, without resetting history. Already-empty
reset preserves an authenticated absent selection. A durable reset
with unresolved reconciliation drops the recipe and carries a separate
recovery obligation through physical host shutdown: the process
reports semantic failure without misrepresenting physical socket,
domain or root-lease retirement.

Generated HumanResidentControlPhase includes ResetOffer, Reset and
ResetCleanup. HumanResidentResetSafety checks exact scope and one-use
confirmation, validated profile before reset, no epoch change on bad
profile, fresh recipe or explicit absence, no ordinary admission with
unresolved reset/no model, and close after join. Focused generated
relation conformance and TLC: four safe models and fourteen expected
mutant counterexamples.

Real private socket acceptance covers unselected startup, already-empty
reset, explicit initial selection, refused unselected messages not
entering history, same-scope renewal and cross-peer/duplicate reset
refusal, model-produced slash text remaining plain text, invalid
profile and fresh confirmation, actual multi-passive-module reset and
new persona, plus an actual post-commit archive obstruction. The
obstructed reset reports its durable checkpoint and unresolved
reconciliation, refuses subsequent ordinary generation and exits with
a clear semantic error after physical retirement. After removing the
private fixture obstruction, a successor restores the exact committed
reset and generates without either archived dialogue. Seventeen
focused regressions passed. Three actual process Memchecks report
zero definite, indirect or possible loss and zero errors;
2,548–3,532 bytes remain reachable in dependency caches.

Remaining common-loop work: catalogue refresh, side question, stream
preview and configuration socket; broader production composition
gates remain open. No deployment or push.

### Native catalogue refresh and terminal publication fence

The retained startup source is an immutable read-only interface.
A reserved human refresh operation lends its cross-thread read Lease
to a constexpr FF awaitable on libuv's existing worker pool, not a
new resident thread or a blocking common-loop file read. Physical
after-work joins retire the Lease before the next continuation.
Only the real Model owner consumes a valid inventory candidate,
including its exact model settings guard, SO catalogue admission,
transport retirement and generation publication.

The controller updates its generation only from the actual joined
catalogue receipt. The ordinary recipe and separate effect-generation
fence then bind the actual selection or its authenticated absence.
A ready refusal preserves the known old generation; lost readiness
drops the recipe and preserves an explicit recovery obligation.
Detached channel frames now publish their single terminal only
after the owner applies the final recipe/generation result; an
invariant failure replaces the terminal with an error and retains
earlier failure evidence. No stale generation can masquerade as a
successful refresh.

The generated HumanResidentControlPhase now includes RefreshSource
and RefreshCommit. HumanResidentRefreshSafety checks physical read
Lease join, valid admitted candidate, immutable generation on ready
refusal, exact idle generation/recipe, unavailable selection and
terminal success after binding. Full affected generated relation
conformance and focused TLC: five safe models, twenty expected
mutant counterexamples.

The real common socket fixture adds a previously missing shape and
assembly SO to the trusted manifest and new persisted endpoint,
refuses the initial missing image without losing the old catalogue,
then actually publishes generation 2. Active removal, replay
incompatibility, changed composition and a FIFO source are refused.
Compatible ordinary generation continues with unchanged frozen
history, model and think changes apply, and a further refresh
publishes generation 3. An external settings conflict loses readiness
without publishing a new generation, refuses further ordinary
generation and reports an explicit semantic shutdown failure.
The unselected socket fixture also refreshes while no model is
selected, then confirms the actual initial selection on the new
generation. Fourteen focused regressions passed; two actual
process Memchecks report zero definite, indirect or possible loss
and zero errors, 2,548/2,676 reachable dependency bytes.

Remaining common-loop work includes full status/control presentation,
side question, stream preview and configuration socket. Production
composition and full acceptance gates remain open. No deployment
or remote CI/push.

### Ordinary streaming and actual status on the common Resident

The common socket now enables the selected endpoint's declared
streaming capability during native recipe binding. The actual
DialogueWait text deltas are detached to the local reply owner while
the common Generate effect remains pending. Only an accepted
preview contributes to its exact route's prefix. Oversize/busy
optional preview refusal pauses previews, without blocking provider
progress or affecting the canonical response. At actual Reply, the
channel verifies the entire accepted prefix against canonical text
and emits only the suffix and one terminal; mismatches are explicit
delivery errors. Provider failure or interruption terminates the
preview route without publishing its unaccepted text to History.
Separate preview and terminal physical credits handle either
independent receipt or a terminal appended to a pending preview.

Status now projects the actual DialogueOwner's current model,
effort and joined usage snapshot, and combines native activity with
common Resident admission/finalization and socket queue facts.
A source/profile control awaiting its receipt is not falsely idle,
and a withdrawn or unresolved recipe is visibly faulted.

The existing generated LocalResidentTextPhase and SocketOutboxPhase
remain authoritative. LocalResidentPreviewSafety adds exact route,
no preview after pause, no preview as terminal, canonical suffix
equality, one terminal and physical preview drain guards.
Focused generated relation conformance and TLC: three safe models
and twelve expected mutant counterexamples.

Real private SSE acceptance holds the actual provider response until
the peer has received the first preview. Another peer observes
actual in-flight model/effort/usage status. The tested complete,
malformed SSE, interrupted-after-preview and oversized-preview
paths preserve canonical output and exclude failed/interrupted
preview bodies from subsequent provider history. A non-streaming
selected endpoint still uses real non-streamed generation. Thirteen
focused regressions passed, plus the final three-fixture
streaming/nonstream/faulted-status rerun. The actual streaming process
Memcheck reports zero definite, indirect or possible loss and zero
errors (2,676 bytes reachable in dependencies).

Remaining private common-loop work: concurrent side question,
control catalogue and the configuration socket. Wider production
owner composition and full gates remain open. No deployment/push.

### Common Resident human control catalogue

The common local socket now implements `/control` using the same
constexpr command declarations, route snapshot validation, typed
catalogue result and socket presentation as the independent native
human session. The common private graph omits `/btw` until its actual
parallel side owner is connected; it does not advertise an unsupported
capability. A panel read retires pending human selection advice and
the actual domain reset offer before terminal delivery. Neither
the command nor its result enters the model request or History.
No new state machine or transition edge.

The exception-disabled focused build succeeded. Four actual dialogue
regressions passed (common resident, common reset, original native
human session and independent socket); these check command spelling
and alias normalization, malformed command refusal, selection and
reset permit invalidation, and absence of provider submissions for
the panel. The remaining private common-loop work is side question
and configuration socket; production composition remains open.

### Concurrent native human side question on the common Resident

The common socket now binds `/btw` to the actual native DialogueOwner's
read-only transient projection and SideQuestionPhase. One ordinary
route and one distinct side route may each own an asynchronous model
receipt; libuv wakes are dispatched by the exact retained receipt FD
and corresponding DialogueTicket, not by whichever operation happens
to be pending globally. The channel keeps distinct binding, request
identity and accepted preview prefixes and reuses the actual side
terminal formatter. No ordinary History record, checkpoint write,
tool surface or automatic model-generated side request is introduced.

Ordinary interruption retains priority while the ordinary turn can
accept interruption. A stop offered during its finalization waits for
the ordinary route to retire; a remaining side question can then be
interrupted independently. An idle side question also works, and a
new ordinary turn or mutable control cannot overtake its settlement.
On shutdown the physical side receipt and terminal outbox drain before
the host loan and root lease are returned. A failed receipt watch is
an explicit unresolved fault, never an invented joined success.
The full command catalogue now advertises the actual connected route.

Actual localhost SSE regression holds both first previews, releases the
side before the main and then in reverse order, observes distinct
active-turn counts, interrupts the remaining side, rejects a malformed
side SSE terminal, and sends SIGTERM while an idle side stream is
still in flight. A cold restart replays ordinary messages only.
No-model side refusal incurs no provider submission.

Exception-disabled focused build and 12 dialogue regressions passed.
Generated LocalResidentTextPhase and SideQuestionPhase relation
conformance, LocalResidentSideSafety and existing parallel-domain
model checks: six safe models and nineteen expected counterexamples
across the focused checks. The new companion checks normal exact
receipt/terminal ordering, exclusion of mutable controls, no overtaking,
interrupt precedence and close after physical output; it does not
claim to prove every failure guard. Two actual process Memchecks
reported zero definite, indirect or possible loss and zero errors,
2,676 bytes reachable in dependencies each.

The private common-loop Configuration Socket and wider production
composition/acceptance remain open. No live activation or push.

### Actual local configuration socket on the common Resident

The common private resident now publishes the same separate
`data/control/config.sock` protocol as the independent native host.
All seven closed method contracts use the existing retained native
ConfigurationDirectory and exact module-work Lease. Identity inspect
and refresh use the existing Identity FF read lane; passive Memory
provider/inventory reads use the existing native inventory lane; control
inspection projects the actual RouteRegistry; cache inspection and patch
commit join the same native DialogueOwner/model control with the
unchanged generation recipe. No Python business owner, arbitrary
configuration dispatch, duplicated repository, or model request is
involved. The two local listener profiles remain distinct.

The common loop reserves one exact configuration route through its
physical receipt and lease settlement. Only an active prompt-capture
transaction excludes identity reads on their shared lane; an identity
refresh during a later compact provider receipt does not change the
captured candidate. Cache mutation/inspection requires the true
idle boundary. New human work cannot overtake a pending configuration
receipt. Both listener outboxes and physical closures must join before
host loan return and root release, including during shutdown. Parser
refusals now publish their actual outbox admission credit as well.

The existing identity/configuration fixture runs unchanged against both
native compositions, including actual native and pinned legacy CLI
oracles, all seven typed methods, persisted cache fields/errors,
configuration parser/profile separation, Memory read-lock conflict and
unchanged storage, concurrent requests during a held ordinary stream,
SQLite busy and invalid profile, wide-value refusal and prompt-cache
stability. The new common mode additionally refreshes identity during
a held Compact model request and proves that the already captured epoch
remains fixed; holds the real cache writer across SIGTERM and verifies
its commit and exact physical route join; refuses and preserves an
occupied config socket path. Both listener paths are gone before the
runtime lock becomes available.

Exception-disabled build passed. Eleven focused dialogue regressions
passed, with a final four-fixture rerun covering the additional held
Compact behavior. Generated LocalResidentTextPhase conformance, five
focused safe models and 27 expected mutants; the independent existing
ConfigurationDirectory safety/guard checker adds one safe model and
three expected mutants. No new hand-authored transition topology.
Final real common configuration process Memcheck: zero definite,
indirect or possible losses and zero errors (3,532 dependency bytes
still reachable); native CLI children passed their strict Memcheck exit
gate. No deployment/push.

The common standalone human dialogue/control/configuration graph is
now connected on the same owner loop. That is not the full production
graph: remaining production startup/owner composition, extension gates
and end-to-end legacy acceptance still require work.

### Direct checkout build and four-shape common Resident oracle

The first actual common-loop four-shape regression revealed a real
presentation drift: malformed generation returned the detached fault
object alone, rather than the native ordinary turn receipt with extent,
closure/checkpoint and failure/cleanup evidence. The common sink now
consumes the actual domain settlement synchronously through the same
terminal formatter as the independent path. An unanswered route cannot
fabricate a successful Reply from an otherwise complete domain
settlement. Domain failure/cancellation remains distinct from the
already admitted Reply and never duplicates a successful terminal.
DSO-backed receipt values are consumed on the owner loop and not
retained by the local adapter. No transition topology changed.

Built from the actual development checkout, not the earlier excluded
source overlay: `build/native-resident-cutover-direct`,
GCC 14.2 Release -O3, `PAL_NATIVE_BUILD_BOOTSTRAP=ON`,
`PAL_NATIVE_BUILD_RESIDENT_OWNER=ON`, IR/HTTP/tests ON,
`PAL_NATIVE_MODEL_NOEXCEPT=ON`, `PAL_NATIVE_LEASE_CHECKING=ON`,
APP/LIVE OFF. The build uses the pinned actual FF, Jacquard, Lease,
CCTZ and clean Portal archives; compared all 63 FF, six Jacquard,
seven Lease and 46 Portal tracked headers against their named commits.
The standalone executable, model host and shape/assembly images
built without the Portal Python extension or the incomplete File
async overlay. ELF dependencies contain no libpython; actual private
process maps during all four shape stream tests show their real shape,
model host and IR images and no libpython. Host ABI 148, IR ABI 32.
Artifact SHA-256 inventory saved to
`build/native-resident-cutover-direct/common-dialogue-artifacts.sha256`;
executable digest
`2a165d371c91ae703d3dfc7483d854ebbe93762b9d3d44400e51244a183a8559`.

Direct-build evidence:

- All 63 independent dialogue-owner regressions passed, with no skips.
  The refresh fixture actually adds the DeepSeek assembly and
  Anthropic shape; its first direct-build run lacked the assembly
  artifact, so the missing target was built and the full suite rerun.
- All 19 four-shape human-stream regressions passed, now including
  both common and independent socket hosts. Tests hold actual SSE
  fragments, exercise provider-heartbeat/invalid-terminal behavior,
  side-question isolation and stateful Gemini continuation, then
  restart and verify authenticated checkpoints. Common ordinary
  opening/round/close receipts intentionally create more incremental
  durable points than the independent one-point diagnostic.
- All 401 recorded SDK/independent shape protocol/actual loaded
  image corpus cases and five native shape CTests passed, no skips.
- Seven additional independent Python legacy versus common Resident
  end-to-end oracles passed: effort, compatible model selection,
  incompatible Compact handoff, Responses/Anthropic/Gemini cross-shape
  handoff, reset. They compare actual visible text, ordered human
  semantic history, durable selection, request models/counts, and
  control/confirmation outcomes across independent run/restart. This
  is ordinary human dialogue parity, not the unmounted production tool
  or plugin graph.
- Five actual common socket Memcheck scenarios (ten real native
  processes, all four shape images and stateful Gemini side) passed
  with zero definite/indirect/possible lost bytes and zero memory
  access errors. No suppressions.

The original production source gate still reports 18 old construction/
effect sites and no admitted production `run` command. The direct
build and ordinary dialogue results close this independent graph's
validation gap; they do not certify the full production composition,
Bunshin, plugin execution, or release acceptance. No production start,
deployment, remote CI or push.

### Real relocatable common Resident bundle

The rich executable target now depends on the exact nine-image roster
already shared by CMake's built-in image registry and NativeBootstrap
install component. A direct `pal-native` build no longer produces an
incomplete no-manifest bundle (the earlier actual direct-refresh run
exposed a missing DeepSeek assembly). The explicit
`pal-native-bundle` target and component layout remain unchanged.
Ninja's actual target relation contains all nine model images.
The relocated-component CTest now checks the common socket entry
against its compiled Resident capability.

Added common-loop end-to-end acceptance both in the direct build and
after a genuine private component installation and relocation, with no
deployment manifest, no loader overrides and intentionally invalid
Python paths. The actual native CLI reads live Identity through the
common configuration socket; ordinary generation restores on restart,
a changed private image explicitly refuses refresh and keeps the
admitted generation, a new persisted endpoint refreshes through the
unchanged bundle inventory, and model/effort selection, transient
side question, subsequent ordinary replay and encrypted checkpoint
all work. Linux live maps confirm the relocated shape, model host
and IR paths and no libpython. Both listener outboxes and closures
join before exit. Absent/symlink/FIFO images are refused by both
independent and common entry before startup or provider submission;
the original private data and unexpected paths are preserved.

On the direct exception-disabled Lease-checked Release build:
15 bundle pytest and one relocated-component CTest passed without
skips. The actual relocated common start/restart Memcheck fixture
ran two native processes: zero definite, indirect or possible losses,
zero access errors, and only the three standard file descriptors
open at exit (2,760 dependency bytes reachable each).
No production runtime, Python wheel installation, plugin invocation
or public `run` activation was performed; the complete production
graph remains unadmitted.

### Default passive Execution clock and predecessor recovery

The actual installed common Resident now declares Memory v6, Checklist
v1 and passive Execution v2 together. A cold upgrade is admitted only
for either authenticated built-in predecessor fingerprint (Memory or
Memory+Checklist); the existing manifest owner still validates the
predecessor shell and detaches History. The upgrade introduces an empty
v2 clock without inferring prior input identities or grants. Existing
Execution payloads remain intact. Explicit deployment manifests do not
receive this automatic introduction. The predecessor journal stays
unchanged until an actual checkpoint save, including an interrupted-turn
repair; a start/quit alone does not rewrite it.

Direct exception-disabled Lease-checked Release validation: 19 bundle
regressions (18 suite cases plus the active-predecessor crash fixture),
two independent legacy encrypted import/continuation cases, six focused
dialogue regressions and the passive-clock driver passed. The actual
common legacy migration Memcheck reported zero definite, indirect or
possible losses and zero memory access errors. The cold roster guard
companion passed TLC, including ordinary checkpoint and active-record
repair, and six negative mutations were rejected. Generated lifecycle
relations are unchanged.

The default clock is passive accounting, not the full Execution owner:
reference-bearing snapshots and file grants remain unadmitted. No new
operation authority, production activation or remote push was performed.

### Default common Resident ordinary-dialogue performance

Reused the independently pinned legacy oracle (without removing its
full prompt or tool schema) and measured the current actual default
common Resident at `a0d67f43`. No deployment override, no Python
interpretation in the native process, no real provider access. Each
order-reversed trial sends the same 104 ordinary human questions over
real Unix sockets to each runtime, with a local synthetic HTTP/1.1
text response. Exact human semantic transcript and terminal text
match for all 104 exchanges. The common native entry authenticates
312 checkpoint publications (opening, round, close), and its
Memory v6, Checklist v1 and Execution v2 payload contains exactly
104 passive semantic input advances with no result references.
The legacy checkpoint has its actual l1_saved receipt. Both native
listener closures join. This is a larger actual composition than
the previous independent dialogue benchmark.

| Trial / implementation | p50 ms | p95 ms | p99 ms | Warm median RSS MiB | Warm median PSS MiB | Peak VmHWM MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Legacy first / Python | 220.310 | 401.698 | 423.455 | 213.71 | 191.33 | 219.03 |
| Legacy first / Common native | 2.063 | 4.433 | 4.956 | 30.04 | 18.84 | 32.71 |
| Native first / Python | 217.916 | 405.771 | 424.557 | 213.75 | 191.31 | 219.35 |
| Native first / Common native | 2.351 | 5.020 | 5.580 | 30.10 | 18.87 | 32.77 |

Warm p50 is about 93–107x lower and RSS about 86% lower in this
ordinary text fixture. As before, the two prompt surfaces are not
identical (legacy request sizes 60,622 to 75,660 bytes; native
1,686 to 16,724 bytes). Different durability schedules, unmounted
plugin contributors, tool graphs, and resident-only process memory
scope preclude a whole-production speedup claim. There is no model
compute in this measurement. No performance tuning was done.

Reproduction using the actual direct Release/Lease-checked/no-exception
build and the pinned independent checkout:

```sh
b="$PWD/build/native-resident-cutover-direct"
export PYTHONPATH="$PWD/src:$PWD"
export PAL_NATIVE_MODEL_BUILD="$b"
export PAL_NATIVE_DIALOGUE_CLI="$b/pal-native"
export PAL_NATIVE_CATALOGUE_LEGACY_ROOT="$PWD/build/native-cutover-legacy-27874658"
export PAL_NATIVE_DIALOGUE_BENCHMARK=1
for order in legacy-first native-first; do
  PAL_NATIVE_DIALOGUE_BENCHMARK_ORDER="$order" \
  PAL_NATIVE_DIALOGUE_BENCHMARK_REPORT="$b/common-bundle-dialogue-$order.json" \
  .venv-native/bin/python -m pytest -q -s \
    tests/isolated_demo/developer/test_native_dialogue_legacy_oracle.py -k benchmark-common-bundle
done
```

Both trials passed (30.37 s and 30.38 s). Reports retain individual
measurements, exact artifact digests, build settings and actual
entry/roster evidence. Re-ran the production source admission audit:
18 old Python construction/effect sites remain, and no public
production `run` is admitted. These ordinary-dialogue measurements
are one piece of the original acceptance gate, not release certification.
The exact native executable SHA-256 for both runs is
`ef47a63072e8c69edff0a1246fe7356375db5023408c822d8bd36ad7b06ea471`.
Both authenticated legacy migration fixtures also passed after sharing
the private endpoint declaration helper (2 passed, 19.12 s).

### Native cold embedding configuration plan and status

The installed human CLI now delegates the two offline advisory Memory
operations `embedding plan` and `embedding status` to the independent
native executable before Python business-owner imports. This is actual
entrypoint handoff, not a Python bridge returning native helper values.
An installed candidate launch failure cannot select Python on the same
operation. Portable environments without a standalone artifact retain
their existing CLI; the native branch does not claim that the rest of
the old memory maintenance command graph has been retired.

Extracted one provider-independent configuration identity implementation
from L3 inventory for both native inspection and plan. The latter applies
a strict typed patch to a detached config and emits the source/target
identity and reembedding decision; libcurl's URL parser has no provider
I/O. Status uses the existing raw exact-width public journal projection,
without needing to open the generation or the embedding backend.
Both hold the exact offline root/package lease; busy native and legacy
owners refuse. No config, journal or generation mutation. Malformed
TOML/JSON, duplicate keys, invalid or credential-bearing URLs, unexpected
files and malformed journals refuse without returning private fields.
No new lifecycle state topology.

Actual exception-disabled Release/Lease-checked direct build:
53 L3/inventory and installed public launch tests passed, including
independent pinned Python plan/status comparisons, normalized identities,
Unicode, remote order/dedup, exact large integers, malformed input,
runtime locks and real installed command handoff without Python Memory
imports. Two legacy CLI focused regression cases also passed. Native
Valgrind on actual plan and status returned zero definite/indirect/
possible losses (plan 200 bytes reachable in the pre-existing IR parser
cache; status zero), zero access errors and only standard descriptors.

This closes the two advisory offline configuration operations, not
embedding execution/resume, installed L3 plugin lifecycle, tool dispatch,
the Bunshin runtime or the full production Native graph. No online
requests, live configuration changes, remote push or production activation.

### One public CLI boundary for implemented Native configuration owners

All ten already-implemented native human configuration routes now use
the installed executable through the public `pal` CLI: identity
show/refresh, control status, memory providers/inspect, embedding
plan/status, cache-reminder show/configure and llm list. The CLI adapter
only normalizes documented argument syntax and runtime-root defaults,
then replaces the process. It imports no resident, Python business
owner, or transitional extension. Argument declarations are shared by
the native adapter and the existing portable parsers. Presence of the
standalone artifact selects the installed composition before the
operation; failure of the selected executable is not a reason to retry
with the portable implementation. This is cold CLI admission, not a
resident per-message language router.

Real privately installed component tests exercise all ten routes with
the actual executable. They compare direct native outcomes, verify the
exact import set before exec, preserve the database for observations
and check a real cache patch. A selected dangling executable is refused
without a fallback or runtime storage access. The actual relocated
common Resident start/restart test now consumes Identity and Control
through this same public CLI during a live host lease, not just from
the direct diagnostic command. The existing offline lease and fixed
configuration port remain unchanged. Memory inspection now emits one
machine-readable typed error when requested, with no partial state.
An explicit empty cache configure is refused as an input error rather
than becoming a show operation. No new state machine or provider
access.

Validation: 109 native configuration/endpoint/identity/L3/public launch
cases, two common Resident direct/relocated cases, 44 portable
configuration/LLM/boundary cases, two focused Memory CLI cases. The final
empty-patch correction was rebuilt and retested against the public
launch and native cache tests. Unimplemented configuration commands
remain outside this admitted native entry inventory. In particular,
the whole production Resident, full extension lifecycle, and Bunshin
composition are not yet certified. No activation, remote CI or push.

### Actual Checklist owner feeds Native Prompt/History

The independent/common Resident previously recovered the real native
Checklist module but did not consume its active plan during ordinary
prompt preparation. The owner now supplies its typed active/remaining
facts through the passive module port; absent owner, inactive plan, and
typed refusal remain distinct. Preflight supplies the existing
`prepare_epoch` checklist evidence and uses the existing history fact
planner, not a second checklist state. The ordinary history selection
retains only immutable pins with indexed checklist evidence, and the
following model projection reuses that exact selection. The closed
history revision invalidates those pins with the series, including
compact/reset. No extra whole-L body materialization or independent
prompt history is introduced.

The active checklist steps are deliberate authored context, matching
the Python reference, not arbitrary checkpoint metadata. Completed
steps and owner fields stay out of the provider request. The former
partial-passive fixtures asserted the active text was absent; that
expectation is now replaced with exact visible-fact assertions based on
an independent actual legacy owner and provider wire oracle. The
new fixture mounts the real pinned legacy Checklist owner, seeds three
passive rows (two unfinished, one completed), sends three ordinary
questions to a loopback provider, and compares the exact checklist fact
against the actual default common Native Resident from a private
authenticated predecessor checkpoint. Two native turns share a process,
then a fresh process resumes. Every wire contains the fact exactly
once, without the completed row or local metadata; the saved Checklist
is unchanged and the Execution clock advances three times. Existing
compact cases verify the new epoch reintroduces the actual remaining
fact; reset cases verify that the cleared checklist does not leak into
the successor. No new model capability or state topology was added.

Final direct exception-disabled Lease-checked Release build passed.
Seven focused dialogue/compact/reset cases and six focused bundle/
predecessor/independent legacy cases passed. Actual common checklist
start/restart under Valgrind (two native processes) reported zero
definite/indirect/possible losses, zero access errors and only standard
descriptors. The full production extension/Execution/Bunshin graph
remains unadmitted; no live configuration or production activation.

### Native whole-L compact transaction preserves an exact active R

The actual Memory checkpoint and Prompt/History owners previously
required idle closed history for compact projection and installation,
even though the native TurnTable replacement already supported retaining
the right suffix. Added an explicit typed active `TurnKey` admission:
nonempty closed whole L, exactly one active right record and no open
round. Idle control/handoff retain their existing boundaries. The
projection validates the captured right token as well as the old
immutable L/cut proof; staging and install bind the same exact tail.
An actual interjection changes that token, so the old staged receipt
cannot install or be reused against the recaptured successor. The
unchanged L can be staged again with the new exact R evidence.

The actual native archive/storage transaction retains R byte-for-byte
with the same token. It publishes a new summary and fixed preamble via
the existing generated cut publication. The durable head joins before
reconciliation; the Memory owner fences subsequent writes with the exact
sequence/cut/right debt until the existing archive receipt succeeds.
A real obstructed archive directory leaves this debt outstanding, and
retry after restoring only the private fixture directory joins it.
The calendar contains exactly the two closed L messages, not active R.
No result/artifact reference authority is added; existing guards remain.

The new standalone driver exercises actual frozen prompt/source and
successor projections, changed R, stale stage/install, real mmap/encrypted
checkpoint, archive failure and retry, and authenticated cold restore.
A second fixture leaves a durable compact with a still-active R and
unjoined outbox. Actual default common Resident startup recovers it:
restores the authenticated predecessor, persists interrupted R and the
new module roster, reconciles L once, then admits a new human turn.
The real provider request uses the installed new preamble and retained
right input, not the old compacted left or preamble. The active record
is never replayed as a new provider submission.

Direct exception-disabled Lease-checked Release build passed; five
Memory checkpoint CTests, 16 existing actual ordinary dialogue compact/
reset/handoff cases, and the new common recovery case passed. Valgrind
on the standalone active-tail transaction and actual common recovery
reported zero definite/indirect/possible losses, zero access errors and
only standard descriptors at exit (1,056 and 3,523 reachable dependency/
cache bytes respectively). Actual TLC passed the new active-tail
guard companion and five expected mutants, and the existing generated
DialoguePhase relation and DialogueCompactSafety model passed. No
new generated lifecycle topology was introduced; the enclosing active
turn must still hold its logical suspension boundary during the physical
storage joins. The automatic preflight Compact effect is still to be
wired into the common TurnProgram, and the full production graph is
not admitted. No activation, remote CI or push.


### Automatic semantic compact on the actual common TurnProgram

The actual default common resident now consumes a real native
`compact_required` budget decision as a typed active ticket, rather
than terminating generation preparation at that boundary. The native
identity lane obtains the next fixed authors through the retained host
loan. The existing native model/Memory/FF semantic compact owner
receives only the frozen L with its old preamble. The validated
successor is installed, the durable checkpoint and calendar archive
join, and the same active R resumes through ordinary preflight on the
new epoch. The kernel still bounds the number of compactions per turn.

The actual common socket fixture checks successful compaction, an
invalid summary, a failed identity profile without provider submission,
and an interruption while a provider compact round is physically held.
The successful path measures three requests (initial, L compact,
retained-R generation); the failed/interrupt paths submit no subsequent
generation. A successful checkpoint after the interrupt retains the
new summary and durably closes R as interrupted. Existing manual
compact and diagnostic control boundaries are unchanged.

The generated Jacquard relation now includes the active need,
activation, resume and abort paths. TLC passed DialoguePhase,
DialogueAutoCompactSafety and its five expected mutants, and the
existing DialogueSafety, DialogueCompactSafety and
DialogueEffectBindingSafety models.

Active provider-opaque compact remains explicitly unadmitted pending
the native successor projection contract. The full production
extension graph remains unadmitted; no Python fallback, production
activation or push.

The direct exception-disabled Lease-checked Release build passed.
All 25 bundle cases and 16 focused dialogue compact/reset/handoff/
common-control cases passed. All four automatic-compact cases ran again
under Valgrind with zero definite, indirect or possible losses and
zero reported memory errors.


### Automatic provider-opaque Compact retains the exact ordinary R

The selected model assembly can now use the actual active compact
transaction with a provider opaque window. The native prompt projection
supplies a sealed detached successor with prospective fixed authors and
the existing ordinary human R. Bootstrap verifies the captured right
extent and the model revalidates its ordinary semantic layout. The
model program compacts L alone, inserts its continuity carrier between
the fixed preamble and R, and measures the full prospective successor.
Idle explicit compact keeps its fixed-only extent. The legacy separate
pending-count admission is unchanged.

The real common socket fixture drives the selected opaque assembly,
the actual Responses shape and loopback count/compact/generation
transport. It checks the old profile and L only on the compact wire;
the counted successor contains the updated profile, the opaque result,
and the same R in order. On success the ordinary generation uses
exactly the verified provider input. A rejected successor count leaves
L unretired and closes the active record without a subsequent generation.
A held physical compact can join after interruption, but no ensuing
ordinary generation is submitted.

The direct Release build passed, seven automatic compact cases and all
nine existing standalone opaque compact cases passed. Three actual
common opaque scenarios under Valgrind reported zero definite,
indirect or possible losses, zero access errors, and only three
standard descriptors at exit. The generated DialoguePhase relation
and expanded DialogueAutoCompactSafety (including opaque successor
verification before publication) passed actual TLC and six targeted
mutants; CompactFixedSuccessorSafety also passed. The existing opaque
model program's count/join topology was reused unchanged.

Remaining budget obligation: an opaque marker's conservative token
bound can include the measured R, whereas local subsequent preflight
can account for R a second time. Exact ordinary provider-count
settlement must be integrated for tight budgets rather than lowering
the stored bound or silently admitting an unverified request. The
production-wide graph remains unadmitted; no activation or push.


### Actual common ordinary preflight settles native provider counts

The default common TurnProgram now enables the existing catalogue
budget verification policy. The selected model may choose a local
verdict, provider probe, or required count. Native Prompt binds the
count seed to the same retained generation request, exact projection
and endpoint generation. The model host opens that count against the
committed mount, not a URL or credential supplied by the resident.
The generated DialoguePhase count open/observe/join/settled branch
carries the read-only verdict before either Compact or ordinary
generation. A shape-owned immediate count result needs no invented
carrier; a physical count must join before its outcome is consumed.
Clarification invalidates the old retained R, and a stop prevents the
next generation. The model host SONAME advances to 149.

The actual common socket fixture now includes cases where an exact
count fits despite the initial local estimate, an opaque compact
successor fits despite adding R twice to its conservative bound,
provider count refusal and interruption while a physical count is
held. The provider count failure is preserved and submits no
generation; the interrupted preflight joins then durably closes R
without compacting or generating. The latter uncovered an older
synthetic invalid-request failure on withdrawal of NeedsCompact:
cancellation now explicitly abandons the stopped ticket, distinct
from actual preparation refusal. The actual counted input equals
the subsequent generation input. Two identical parsed successor
count bodies were observed after compact in the fixture; the
current byte-digest cache does not reuse that pair. Record this as
a later optimization rather than weakening exact admission.

The generated relation and DialogueCountSafety passed actual TLC and
four targeted counterexamples (early verdict, stale R, failed
verdict, stopped submission). The expanded auto-compact checks and
six mutants and existing DialogueSafety, DialogueCompactSafety and
DialogueEffectBindingSafety also passed. Native-only common
ordinary-dialogue budget verification is now wired; this still
does not admit the full production extension graph. Source audit
continues to report 18 old construction/effect sites. No activation
or push.

The direct exception-disabled Lease-checked Release build passed.
The 32 actual bundle cases and 14 selected dialogue cases passed.
All 11 automatic budget/compact cases passed again after the explicit
withdrawal contract was installed. Four count scenarios under
Valgrind (tight successor, provider refusal, held count and fitting
count) had zero definite/indirect/possible losses, zero access errors
and only standard descriptors; the final held-count run repeated
that result after the withdrawal change.

### Cold Identity owns the actual archive calendar policy

The former standalone human composition passed UTC independently at
manual/automatic Compact, Reset and portable model handoff. The actual
legacy RuntimeApp instead initializes ResidentHistory using the startup
user preference. A narrow native read of the default user's timezone
now runs once on the existing Identity SQLite/FF owner during cold
initialization. The detached result is published with the lane's
initialization receipt. It does not read, decode or publish the persona
projection, so a warm recovered preamble can still survive an invalid
prospective persona. No new SQLite connection or mutable preference
store is introduced.

The chosen archive calendar is retained for the process lifetime and
is passed through all four operations, including renewed model recipes.
Explicit manual timezone override remains intact. A missing preference
uses UTC; an invalid named zone follows the legacy UTC default with
a visible startup diagnostic; a storage read error refuses startup.
The native calendar applies the existing CCTZ validation. Historical
timestamp/partition and archive commitment relations are unchanged.

The actual common socket fixture verifies a persisted non-UTC zone,
a database change during the process with unchanged archive policy,
restart selecting the newly configured zone, and Reset using that
new zone. Missing and invalid preference cases verify the explicit
legacy UTC behavior. The native archive's actual records, dates and
zone are compared with the original independently pinned legacy
ConversationTextJournal in a separate Python interpreter. Automatic
semantic and opaque compact fixtures exercise the same non-UTC
policy, and the actual portable handoff fixture distinguishes the
explicit manual zone override from the retained default zone.
The Identity lane driver verifies the narrow startup read remains
independent of later malformed persona/profile updates.

Direct exception-disabled Lease-checked Release build passed. Fourteen
actual common auto-compact/calendar cases, seventeen focused dialogue
cases (including portable handoff, reset and identity), and both
Identity/Calendar CTests passed. The three calendar cases used the
pinned independent writer; Memcheck on their four actual native
processes reported zero definite/indirect/possible loss, zero memory
access errors and only standard descriptors. No new state-machine
topology or runtime activation.

### Actual common Resident consumes persisted Channel recovery configuration

The resident's local physical socket previously discovered a synthetic
`pal:local-human` identity even when the runtime contained actual
`channel_endpoints` rows. The native cold configuration owner now
consumes the canonical root from the host holding the actual retained
runtime lease. One SQLite transaction selects the exact stored recovery
binding and repairs it using the existing wizard's declared values,
preserving an existing alternate endpoint identity, ancillary fields
and unrelated endpoint rows. Empty configuration introduces the
reserved wizard identity and a relocated reserved socket binding is
updated. An unrelated channel occupying the reserved identity is
explicitly refused (rather than overwriting it), as are absent
schema or failed storage writes. No implicit diagnostic fallback.

The committed endpoint identity is handed by value to the actual
LocalHumanSocket/HubDirectory discovery before physical setup and
publication. The existing private fixed recovery socket path and
generated physical lifecycle remain unchanged. The common readiness
receipt now names the mounted channel endpoint and counts other
active attached declarations which remain unmounted by this
composition. It does not contact, install, or grant access to
additional providers. Explicit independent low-level fixture
sockets retain their original fixture-only identity.

Six actual startup/configuration tests exercise creation, restoration
of a custom disabled/detached record, relocated binding, reserved-ID
collision, absent schema and an aborted SQLite update. Successful
records are compared against the actual independently pinned Python
wizard/repository in a separate interpreter on a detached DB copy;
other records remain byte-for-byte unchanged. The three refusal cases
publish no socket, perform no provider request and retain all rows.
Private fixture schemas now declare the real channel table instead
of relying on its absence. The overall extension/provider graph remains
unadmitted; this change is the cold recovery configuration ownership
cut, not a complete ChannelRuntime replacement.

Direct exception-disabled Lease-checked Release build passed. All 41
bundle cases, nine actual common dialogue cases, 19 shape-stream
cases, two independent actual legacy/common end-to-end cases and
the local physical Hub CTest passed. The existing generated Hub
relations and five TLC models passed with twelve expected mutant
counterexamples. Three actual startup/configuration Memcheck cases
(custom recovery and two refusals) reported zero definite, indirect
or possible losses, zero memory access errors and only standard
descriptors. No production activation or push.

### Fixed core system policy authored by the actual Native Prompt owner

The persisted-identity common Native composition previously supplied
identity, repository work guidance and actual checklist/history context,
but omitted the legacy core's fixed source-of-truth, context authority,
operating, priority and mutation-boundary system fragments. These five
capability-independent policy authors now share one packaged canonical
resource with the portable Python provider. Their exact original content,
section, title, priority and system placement are independently compared
with the pinned legacy provider in a separate interpreter.

CMake validates the compiled fixed section inventory and embeds a
constexpr text table; the Native hot path does not load/parse the shared
JSON or import Python. The existing native epoch author/renderer seals
the policies together with the other fixed contributions at cold
bootstrap, compact/handoff and reset. It never injects a correction into
a warm fixed history. The actual checkpoint-upgrade fixture verifies
identical old fixed bytes through the warm turn and compact source, and
exactly one copy of each new policy after the committed successor.
The actual relocated installed-binary fixture verifies system-role
placement and no duplicate warm policy text. Explicit fixture-only
preambles and tool definitions remain unchanged.

The additional truthful fixed instructions increase the actual prompt
budget; the synthetic tight-budget fixture was enlarged by 720 tokens
to retain the original L-fits/combined-exceeds/compact-successor-fits
geometry, and all eleven count/compact scenarios passed with the new
actual fixed text. No new tool capability, protocol, or state machine
is added. The capability-dependent prompt and extension graph remains
unadmitted, and no production activation or push.

Direct exception-disabled Lease-checked Release and actual native
prompt driver builds passed. 41 bundle, 20 focused native dialogue,
24 shared prompt/infrastructure/driver and three independent
legacy/common end-to-end cases passed, along with the native epoch
CTest. The actual warm-upgrade fixture's two native processes under
Valgrind reported zero definite, indirect or possible losses and zero
memory access errors. Existing generated phase relations were reused.

### Passive Execution v2 logical checkpoint records

The common ordinary-human composition now restores and captures the
canonical typed logical snapshot and result records using its existing
native logical Store. It preserves the exact legacy field and tuple
structure and uses the Store's existing semantic-turn expiration, not
a second clock or parallel restore state machine. Record keys and
numeric representations are checked before install. The private port
still exports only capture and semantic user ticks: no file-operation
API, grant or additional tool is mounted, and no private records are
sent to the provider. A nonempty separate result-snapshot reference
ledger still requires its corresponding owner and remains refused.

The actual common socket fixture begins a private ordinary turn,
persists records authored and normalized by the independently pinned
Python logical owner into its authenticated journal, then restarts the
native process and completes another ordinary turn. It checks exact
retained metadata, expiration at the next semantic turn, and absence
of metadata in the provider request. The native module test also
checks roundtrip capture and malformed identities, ranges, source,
retired state and nonempty reference-ledger refusal.

Direct exception-disabled Lease-checked Release build passed. Eight
focused bundle tests and the passive Execution CTest passed. The
two actual socket runs under Memcheck reported zero definite, indirect
or possible losses and zero memory access errors. Existing generated
logical restore/lifetime phases were reused without topology changes.
No production activation or push.

### Provider commitment receipts leave the Shape request metadata contract

Streaming Shape drafts and History's assistant-delta writer now append
typed provider item receipts to the Message owner record, rather than
building a generic JSON metadata array. This preserves the distinct
absent/empty/canonical/noncanonical historical states. The legacy
message converter imports canonical receipt rows and retains opaque
old values without granting typed settlement authority; durable
checkpoint and response export retain the established metadata key.
The actual Model recovery policy and historical unsigned-draft repair
read the typed evidence. Shape validation, count projection and model
views no longer enumerate or require that local commitment key.
The remaining private recovery replay marker and generic admission
boundary have not yet been fully retired.

New tests change the receipt independently of semantic parts in
an actual authenticated native checkpoint, restart the installed
native dialogue and complete a second provider request. Canonical
and noncanonical receipts remain in the durable old record but
never appear in the provider request. The frozen History driver
compares unchanged semantic JSON and exact cold owner export.
The native stream item tests also verify generation and settlement
receipts. No state topology changed; existing generated draft and
History relations were reused.

The owning Message layout changes IR SONAME to 33, Model Host
SONAME to 150 and image ABI to 96. The actual direct exception-disabled
Lease-checked build and all four Shape images were rebuilt; readelf
confirmed the executable and each Shape image link the new IR SONAME.
Eight History/Checkpoint/Host CTests and five Shape CTests passed.
Four targeted bundle cases, 58 stream/cold History cases, five
independent pinned Python/common native dialogue comparisons, 74 Model
Service/item cases and four direct/relocated bundle cases passed
(158 distinct targeted checks). Four actual common native stream
processes under Valgrind had zero definite, indirect or possible
loss and zero memory errors; the two-process old opaque receipt
fixture also passed with unsuppressed Memcheck error-exit gating.
No production activation or push.

### Retire the generic message-Metadata admission from all native Shapes

The last provider-private wire alias is imported into the explicit
`RecoveryReplay` strategy control (absent, preserve, malformed).
DeepSeek hook adaptation is a separate typed owner receipt.
The legacy converter/export retains exact old values, including
malformed spelling, without manufacturing a valid recovery fact.
The loaded DeepSeek assembly, native response transform, replay
guard and Anthropic codec now consume the typed control directly.

Native Shape validation no longer counts or whitelists message
Metadata fields. The model-selected MetadataView has constant empty
visibility. History/count projection no longer enumerates generic keys
to decide normalization. The actual provider grammar still checks
the previously required precise endpoint/model/shape binding, enabled
hook, role, region and valid recovery fact. Authored context identity,
role, replay, semantic part and effort/scope guards remain explicit.
The detached legacy all-record export preserves local extensions; it
is not the model-facing view. This removes the specific message
Metadata admission boundary, not the outstanding full resident
composition or Python compatibility-path debt.

IR SONAME 34, Model Host SONAME 151 and image ABI 97 rebuilt together
in the direct exception-disabled Lease-checked Release build. All
image dependencies were verified with readelf and the targeted ninja
build was current. Tests exercise detached raw/model projections for
all four actual Shape images, identical provider bytes despite
arbitrary owner annotations, same-selection L cache reuse, and
unbound/malformed recovery refusals with zero provider submissions.
The actual loaded DeepSeek assembly fixture produces a truncated
private replay with a typed control and exact legacy export. Old
negative fixtures which equated arbitrary local annotations with
invalid requests were replaced by genuinely unsupported vision
inputs; their original cache and no-submission assertions passed.

85 IR codec, 87 L/R projection (70 unaffected cases plus nine new/
updated cases and eight corrected refusal fixtures), 58 stream/cold
History, five independent pinned legacy/common resident dialogues,
16 bundle budget/restore cases and 13 native CTests passed: 264
distinct targeted checks. The two actual common stream processes
under Memcheck report zero definite/indirect/possible loss and zero
memory errors. A test-only concurrent local MessageView lineage was
caught by Lease and corrected by ending the first view before taking
the next one. No new state machine or Jacquard transition topology,
and no production activation or push.

### Actual Native Memory cold restore admits all legacy readable schemas

The legacy Memory runtime state port has declared v1–v6 readable,
but the independent Native host had admitted only v6. The actual
Native Memory declaration now names the full readable inventory and
reuses the existing cold History converter, detached retired-L2
validation and metadata/cut owners. The installed predecessor
introduction computes authenticated fingerprints for the two already
supported predecessor rosters across those declared schema versions.
It does not use checkpoint data to choose a new module graph or
fabricate historical Execution inputs. Other unmounted modules and
unsupported execution schemas remain explicitly refused.

The manifest owner now also verifies the recorded schema fingerprint
when the stored hash already equals today's compiled fingerprint:
readability alone cannot legitimize an old schema relabelled with
the current hash. This is a persisted identity guard, not a message
metadata admission. A successful old cold start alone leaves the
original authenticated envelope unchanged; its first real successor
save rebases to the current v6/v1/v2 roster. Existing L2 projection
data is checked and retired, as specified by the Native Memory owner.

The actual historical v1–v5 writer field sets were checked against
1f0fb360, cfa76c88, 3a7bbe94, c84871d4 and 73ceabe3. The independent
pinned Python MemoryRuntimeStatePort prepares and exports the old
fixture data; its runtime_spec_hash computes the predecessor
fingerprint. All 20 combinations of five readable old Memory
schema versions and four supported historical rosters are persisted
as actual authenticated private journals, restored without a write,
then advanced through the actual common native Resident socket and
restarted from the recaptured current roster. Exact retained L1
identity and semantic text, epoch, existing cut incarnation and
retirement of L2 are checked. Four invalid relabel/schema/projection
cases preserve the old journal and submit no provider request.

The actual exception-disabled Lease-checked Release build is current.
28 focused bundle cases (including the 20 old combinations and four
original v6 roster regressions), two independent legacy-process
migration cases and 12 native manifest/Memory/restore CTests passed:
42 distinct targeted checks. The oldest Memory-only fixture also
passed with unsuppressed Valgrind error-exit gating on its four
private process runs; the common socket process reported zero
definite, indirect or possible losses and zero memory errors.
No new state machine, no topology changes, no live activation or push.

### Common native human ingress resolves the actual command registry

The common channel no longer independently tests command names to
decide status, interrupt, quit, side-question and catalogue paths.
The one constexpr built-in declaration now specifies each typed
ingress disposition in addition to names, aliases, usage and mounted
slots. The retained HumanSession resolves the actual committed
RouteRegistry mount/slot under the exact host graph loan and returns an
owning plan. Its route observation requires the owning thread, active
mount and Ready/Consuming session; it never changes the session or
grants model output authority. Catalogue controls still execute through
their existing actual session transaction. The physical common socket
consults this resolver for immediate controls and revalidates a deferred
eligibility hint before admitting its separate reply route. Standalone
diagnostic immediate classification uses the same fixed declarations.

Actual direct and relocated bundle fixtures exercise uppercase command
and bot-suffix normalization, live alias refresh, transient side
questions and unknown/malformed control refusals without provider
submission. The common active-side fixture checks mixed-case status
and interrupt while distinct routes are in flight. The Human session
driver verifies before-activation, foreign-thread and retired-owner
refusals and ordinary input separation. No new state topology, no
change to tool authority or channel/sidecar permissions. The unmounted
plugin command publication graph remains an integration requirement.

The direct exception-disabled Lease-checked Release build is current.
Two actual bundle and fourteen targeted native common/independent
human owner cases passed. Existing generated LocalResidentTextPhase
relation conformance, five safe TLC models and 27 expected mutant
counterexamples passed; this is formal topology evidence, with the
actual route-selection guards separately exercised by runtime tests.
Two common side-stream processes under unsuppressed Memcheck reported
zero definite, indirect or possible losses and zero memory access
errors. No production activation or push.

### Historical context identity leaves the generic message metadata map

The seven context identity annotations (author, turn scope, context key,
kind, history fact, source call and source name) now reside in a sparse
typed History owner record. The legacy record converter retains the
original spelling and noncanonical values. History visibility, compact
source selection, Checklist contributor, closure and cache anchor scope
read typed facts instead of JSON keys; existing exact context identity
guards remain in effect. Detached model values carry only the necessary
derived context facts, not the underlying owner record. Arbitrary old
annotations on an ordinary message no longer trigger the settled-history
author-type rejection. Source identity remains provenance, not an access
grant. Other context revision payloads and older durable extension fields
remain a separate owner-record audit; no new tool authority or state
machine topology was introduced.

Coherent exception-disabled Lease-checked Release build with IR SONAME
35 / Model Host SONAME 152 / image ABI 98, including the actual bundle,
four shape images and affected drivers. The final executable's NEEDED
entries identify the matching IR and model host libraries. The explicit
record export and semantic export are exercised independently, including
noncanonical old context records. All four actual Shape images send
identical wire bytes with varied owner annotations and reuse frozen L.
175 IR and L/R tests, 58 stream/cold History tests, seven targeted native
CTests and the actual common Checklist versus independent pinned legacy
fixture passed: 241 distinct focused checks, no skips. The Checklist
fixture repeated under unsuppressed Valgrind error-exit gating; both
common Resident processes reported zero definite/indirect/possible losses
and zero memory access errors. No new formal topology, production
activation or push. The full public composition gate remains open.

### Public endpoint removal delegates to the actual Native catalogue owner

The established `pal llm delete <endpoint-id>` syntax now uses the same
argument declaration for the portable and independent Native entrypoints.
When a standalone Native artifact is installed, cold public dispatch goes
straight to the existing C++ offline endpoint removal transaction before
importing any Python business owner. It keeps the existing exact endpoint
and human receipt; the Native owner must obtain its offline runtime lease
and preserve credential material. Refusal of a live-root lease, a missing
endpoint or a broken installation never retries through the portable
repository.

The actual installed NativeBootstrap fixture checks pre-exec imports,
lease refusal with no database changes, matching stdout and complete
durable state against the independently pinned legacy process, repeated
removal refusal, and missing executable refusal. All 36 focused public
launch, endpoint mutation, portable parser and CLI tests passed with the
actual ABI 98 bundle. No new native topology or C++ business operation.
The existing native insert declaration and legacy flag-based add are not
yet one public configuration contract; the full resident graph remains
unadmitted. No activation or push.

### Actual Prompt context revision and Checklist facts use typed History records

The existing sparse context record now also owns revision/replacement,
withdrawal, title/action, event identity and historical Checklist
active/remaining/count on actual Prompt-context messages. Canonical
numbers use uint64, remaining steps use a string vector, and old
noncanonical spellings remain lossless opaque values at import/export.
The actual Prompt planner constructs those entries directly; Checklist
history observation consumes typed facts without looking up message
metadata JSON keys or reparsing its saved remaining list. The existing
absent-list, malformed-list, count-only reminder and closure distinction
is preserved. An arbitrary non-context annotation with a checklist-like
name is not interpreted as a real Checklist history fact. Other
semantically unrelated extension records with the same keys remain
opaque. No change to tool authority or lifecycle topology.

Coherent exception-disabled Lease-checked Release build, with real
executable NEEDED entries for IR SONAME 36 and Model Host SONAME 153;
matching image ABI 99. 91 IR cases, 7 native CTests, 58 stream/cold
History cases, all four actual Shape metadata/L-cache selection fixtures,
and the independent legacy/common Native Checklist dogfood passed:
161 distinct focused checks, no skips. The new fixture varies actual
Prompt-context revision and list facts; stable semantic body bytes are
identical and same-selection frozen L is reused. Changing the selection
itself deliberately invalidates the cache; the initial test assumption
of reuse across that change was corrected. The Checklist fixture ran
under unsuppressed Valgrind and the two common Resident processes
reported zero definite/indirect/possible losses and zero access errors.
No production activation, push or full-release claim.

### Record identity and semantic cache equivalence follow the typed owners

The frozen submission proof and ordinary record equality now compare the
context record, derived context facts, committed provider item records,
legacy recovery marker and protocol adaptation receipt that had previously
left the generic metadata map. Canonical typed values and opaque legacy
values retain their respective equality rules. This closes an omission
where changing a detached local record could be mistaken for an identical
record. Semantic projection equivalence separately compares context
visibility/cache facts, not local revision or receipt contents. Actual
settled cache inheritance is tested: an owner revision-only change keeps
the immutable projection, while a context identity that changes visibility
produces a new projection and omits that message.

Detached History wire copies remove all raw owner records and retain only
the existing required typed model/context facts. The fixed-preamble
successor admits only its clean authored instruction contract, including
the newly separated owner fields. No ABI layout, provider authority, or
Jacquard topology change.

The coherent exception-disabled Lease-checked Native Release bundle was
rebuilt. 12 relevant native CTests, eight actual common Resident and
pinned Python independent control/migration process oracles, thirteen
Checklist/active Compact/recovery bundle cases, and 58 stream/cold History
cases passed: 91 distinct focused checks, no skips. The native TurnTable
driver also passed unsuppressed Valgrind with no definite/indirect/possible
loss and zero memory access errors. No production activation or push.

### Conversation archive facts are owned by the actual Turn record

Turn construction/import now detaches the three conversation-level
annotations (tracking, input origin and reply ledger) from the generic
turn metadata. Canonical reply rows contain owning string identities,
text, typed timestamp and partial flag. Noncanonical old rows and
unknown extensions retain their durable representation. Reply
publication updates that record directly. All live record revisions,
rollback/cold restore, detached checkpoint and frozen compact headers
carry the same passive record; exact frozen proofs also compare it.
Archive projection reads the typed facts without reparsing canonical
reply JSON. Legacy record, frozen-header and explicit Python selection
metadata serializers reconstruct the original keys and values. No
change to reply correlation, archive redaction, authority or lifecycle
topology.

The actual independent Release bundle and affected drivers were rebuilt.
Seven relevant CTests, eight independent pinned legacy/common Resident
dialogue and control comparisons, 16 Checklist/Compact/archive policy
bundle cases and 58 cold History and ordinary stream cases passed.
The durable active Compact/archive join fixture additionally passed
under unsuppressed Valgrind: no definite/indirect/possible loss and no
memory errors.

The transitional Python edge was also rebuilt against the same actual
IR SONAME 36 / Model Host SONAME 153 / image ABI 99. This surfaced an
old dependent-include issue in compact_replay.hpp, corrected by
including its actual replay guard declaration. The cached live build
also required the existing local SQLite/TOML/CCTZ dependency paths.
The pinned shape-only Portal checkout lacks the Python bool converter;
the live edge used its original local Portal checkout (HEAD
7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0, with pre-existing uncommitted
Python backend changes, not changed here). Its python.h and
python_converters.h SHA-256 respectively:
8152dbc8ab524ed20e13a06f49343ea4d2cf8e01645295918288a43db22d0a70,
3d6af035e2e340d38d57eb7e1d5447f96bcfb9b24982377b9f398b37335b2fb3.
The old test directory's four ABI 80 Shape images were explicitly
rebuilt before the final run; all four loaded images now depend on IR
SONAME 36. Complete focused History TurnTable and archive checkpoint
Python Facade suites: 188 passed, no skips, bringing this step to 277
distinct local checks. This is local transitional edge verification,
not a reproducible production release from a clean dependency pin.
No installation, runtime activation or push.

### Native explicit endpoint declaration and presentation through the public CLI

The already implemented native catalogue insertion and presentation-only
update transactions now have the public launcher syntax `pal llm add
--declaration <row.json>` and `pal llm update <endpoint-id> ...`.
There is no Python database or model-business owner on either path.
The argument-only adapter preserves optional/clear distinctions, rejects
duplicate options rather than collapsing them, and delegates declaration
and durable validation to the actual C++ owner. Explicit Native syntax
refuses a missing executable rather than falling back. Existing
flag-based add/replace remains unchanged and is not claimed migrated.

The actual installed NativeBootstrap fixture checks before-exec imports,
offline lease refusal, exact inserted row including opaque declaration
values, presentation patch, duplicate and invalid-argument refusals,
and preservation of active settings and credential sentinel bytes.
The previously imported endpoint integration fixture lacked its
compact_gate fixture import; corrected it so its actual native
insert/select/ordinary-generation/restart scenario runs again. All 84
focused native public launch, insert, presentation, portable CLI and
launcher tests passed without skips. No new C++ business contract, no
provider access beyond the existing private loopback fixture, no
installation of the candidate into the working runtime or push.

### Native endpoint replacement planning and authenticated resident History observation

Added the actual read-only public/direct check-replacement declaration
operation. It uses the existing leased catalogue and bounded declaration
reader, resolves the exact source row, compiles source and successor
through the same actual installed Model/Shape/Strategy image compiler,
and re-observes those images. The transition uses the durable replay
origin, actual SO effort support and permitted level-set inclusion;
old alias removals identify only the affected alias unless the primary
route also changes. The current Native origin intentionally includes
the explicit replay contract, which the independent pinned predecessor
did not yet know. This is a deliberate current-contract difference, not
a new generic metadata admission.

For changed routes the real bootstrap reads the authenticated resident
journal using the existing read-only key/journal implementation and
observes known Memory v1-v6 records, opaque replay identity, turn effort
pin and legacy message effort binding. Unreadable/unknown history
refuses rather than being treated as an empty history. A separate role
database or unresolved link is explicitly unverified, not declared safe.
Only route identities and the checkpoint sequence cross the observation
boundary; no original prompt, reasoning or credential data is emitted.
The operation does not write any catalogue or state; a complete role
history guard and the actual replacement commit are still required.

The actual exception-disabled Lease-checked Native bundle rebuilt
without changing IR/image ABI layout; the host added a new explicit
transition entry. 98 distinct focused configuration/launcher tests
passed, no skips. The new actual loopback fixture compares resident
binding observations and legacy origin behavior with the independently
pinned 27874658 Python process; cases include unchanged presentation,
URL and effort changes, replay contract changes, opaque/partial legacy
markers, unrelated history, old alias removal, unsupported schema,
separate role-store evidence and unchanged durable catalogue/journal.
Native check processes also ran with Valgrind error-exit and loss
gating. No new state topology, runtime activation or push.

### Actual checked Native catalogue replacement transaction

The explicit native replacement operation now applies one complete
admitted declaration to an exact existing endpoint identity. It repeats
source/successor SO policy compilation, image observation and relevant
authenticated resident-history inspection under the actual offline
runtime lease. A prior read-only result is not admission. The enclosing
owner alone constructs the move-only checked storage input. When a
route change has no resident conflict, an existing independent role
runtime still refuses; absence is protected by the existing lifecycle
exclusion lock through the writer transaction. This is an absence
fence only, not independent role checkpoint compatibility or process
management. Same-route changes require no role-history claim.

SQLite BEGIN IMMEDIATE verifies the exact predecessor row and applies
the typed complete successor. Complete inventory/readback, exact total
change count and explicit commit/rollback settlement retain unrelated
rows and settings and never touch the credential store. The original
creation timestamp remains. Public explicit declaration replacement
does not import a Python business owner. The older flag-based
add/replace wizard and full independent role-history compatibility
remain open; production graph is not certified.

The actual Native Release bundle rebuilt. 110 distinct focused
configuration, public launcher and replacement checks passed with no
skips. New cases include independent pinned repository durable parity,
actual loopback history refusal after a previous clear observation,
a compatible effort-set replacement followed by real Native restart
and generation, held lifecycle/root leases, unverified role directory,
trigger abort/ignore/rewrite/other-row writes and deferred COMMIT
failure. All 12 dedicated replacement cases additionally passed native
process Valgrind loss/error gating. No new topology, no runtime
activation or push.

### Actual passive Native role-history route observation

The public read-only replacement check now observes the separate role
store under its existing lifecycle exclusion. It verifies the actual
v8 authenticated role checkpoint envelope with the existing runtime
master-key purpose derivation and OpenSSL Fernet implementation,
compares all public/private/runtime-snapshot identities, and reuses the
native resident History binding inspector. Only endpoint identities are
retained, never decrypted history, prompt or credential material in the
receipt. The role SQLite database is opened read-only in one snapshot.
Known role schema rosters (29–32, exact queried tables) are inspected
for nonterminal assignment references and typed attempt artifact
references. Artifact contents are read through no-follow bounded paths,
and their existing typed digest must match before any endpoint
reference is admitted. The native bounded JSON scanner refuses malformed
or duplicate-key values. No key is created for an empty role store.

A successful content observation is separate from role-runtime
quiescence: the diagnostic exposes role_history_checked, role_conflicts
and typed observation failure while the actual mutation still refuses
a separate role runtime. This introduces no worker execution, process
control, tool surface or remote-access features. Full independent
role-history mutation admission is not yet certified.

The actual exception-disabled native bundle was rebuilt. 120 focused
public configuration, replacement and independent pinned legacy
comparison checks passed, no skips. Ten new role-store cases also
passed under native process Valgrind loss/error gating. Tests use the
actual existing Python v8 envelope writer and role schema, compare
affected IDs with the pinned legacy replacement guard, and assert
catalogue, key and role database remain unchanged. Corrupt ciphertext,
identity mismatch, unknown Memory/role schema, assignment parse and
duplicate-key failure, artifact digest mismatch/symlink, busy lifecycle
and empty no-key store are covered. No production activation or push.

### Offline catalogue replacement with stopped role history

The explicit declaration replacement now holds the existing role
lifecycle exclusion through the actual catalogue transaction when
a wire route changes. It requires authenticated compatible role History
as well as passive stopped-store evidence; content observation alone
is not permission to write. Missing or malformed evidence, a pending
archive cutover and any published Manager entry refuse. Manager entries
are not contacted or removed (including stale publications). Recorded
local group identities come from the same read-only role-store SQLite
snapshot; an attempt can reuse a recorded birth only when its lease
resource, fencing token and group match. Linux process observations
check the recorded birth and group presence; on other platforms group
presence/identity uncertainty refuses rather than guessing. There is no
new execution capability, worker lifecycle action or remote transport.
The independent absence fence rechecks absence while locked.

The actual exception-disabled Lease-checked Release bootstrap rebuilt.
126 focused configuration/launcher/replacement checks passed, no skips;
all 16 role-history cases also passed native-process Valgrind loss/error
gating. New cases prove compatible authenticated stopped role data is
retained across the real replacement transaction, empty stores do not
create keys, affected role history refuses, publication/cutover markers
remain unchanged, and a harmless test-owned local process group blocks
replacement until stopped. Existing malformed artifact/identity tests
remain enforced. No new transition topology. The legacy flag-based
wizard, live configuration and full production owner graph remain open.
No runtime activation or push.

### One Native intent rule for public startup and installed configuration

The shared-syntax configuration launcher no longer chooses legacy
Python ownership merely because the standalone executable is missing.
All eleven implemented shared routes use the same native-intent rule
as public run, including an installation with a transitional extension
but no standalone artifact. A missing executable or selection error
does not import the Python operation owner. Genuinely portable
installations still operate as before; explicit declaration operations
always select Native. This corrects an actual public composition edge,
not all remaining flag-based configuration operations.

39 focused launch, actual installed Native public handoff, and LLM CLI
checks passed without skips. The production graph remains unadmitted;
no deployment, topology change or push.

### Actual cold Native plugin configuration storage

The independent fresh storage initializer now owns the existing
plugin-bundle schema alongside endpoint, settings and identity tables.
It verifies the empty plugin configuration through the same native
read-only owner used by the new private check-plugin-configuration
diagnostic, before publishing the staged SQLite file. The typed
snapshot observes the explicit first-party enabled preferences and
persisted third-party identity/version/enabled facts in one SQLite
transaction. JSON null means manifest default; absent bundle table is
distinguished from a present empty inventory. No previous attachment
flag, executable entrypoint/path, opaque configuration or secret is
consumed. Malformed/duplicate rows and query errors are refusals;
no implementation loading, activation, new execution authority or
plugin lifecycle changes are included.

The actual exception-disabled Lease-checked Native executable rebuilt.
51 focused configuration, public launch and fresh storage checks
passed without skips (including real local dialogue/restart). Fixed
the previously missing compact_gate fixture import in the storage
roundtrip test. The 11 dedicated new plugin configuration cases also
passed Valgrind error/loss gating, including the storage initializer.
The independently pinned legacy PluginSettings and
PluginBundleRepository populate and read the Native-created database
and compare the same passive roster with the actual native command.
No new transition topology, production activation or push. The full
plugin publication and runtime composition remain open.

### Actual first endpoint selection in the native configuration transaction

The public explicit declaration insertion now also supports
`--set-active`. This is initial selection, not a model-switch shortcut.
The Native owner requires an enabled admitted SO declaration, no
authenticated resident checkpoint and role-runtime absence under the
existing lifecycle exclusion. The one-shot move-only selection value
carries the exact target identity. Inside the same BEGIN IMMEDIATE
transaction the writer checks no active setting exists, inserts the row,
writes the exact active setting, verifies raw selection and complete
catalogue, and checks the total expected write count before commit.
Existing active settings, role evidence, checkpoint, malformed data,
disabled targets, unexpected writes and commit failures refuse. There
is no change to effort settings, stored credentials or any provider or
role execution capability. Established sessions still use the ordinary
human model switch/Compact path, not offline selection.

The actual exception-disabled Lease-checked Release bundle rebuilt.
167 distinct focused configuration, storage, public-launch and endpoint
tests passed without skips. A real standalone public CLI handoff then
started the native ordinary dialogue fixture with the newly selected
model, committed its first checkpoint and refused an attempted cold
first selection even after deletion of the active setting. The
independent pinned legacy repository produces the same stored selection
and declaration on a fresh root. Added trigger abort/ignore/rewrite/
unrelated-write and deferred foreign-key commit cases, role exclusion,
existing active, disabled, and duplicate-flag refusals. The final
one-shot value consumption change was checked with 53 insertion and
initial-selection regressions; all 13 dedicated cases passed again
with native-process Valgrind loss/error gating. No new generated topology and no
production activation or push; the old flag-based wizard and complete
resident graph remain open.

### Common Resident composition is a reusable Native library

Extracted the actual already-working common ordinary-dialogue graph
from the diagnostic CLI translation unit into
`pal_native_resident_bootstrap`. It now owns its stable Dialogue effect
port directly, uses the same existing Resident/History/Model/Memory/
Control/Channel owners, and returns a typed startup/close/output code.
A caller-supplied detached diagnostic sink handles output. The shared
presentation library owns only receipt-to-JSON/wire projection; the
serial comparison CLI no longer contains the common graph. The common
cold startup uses a small physical receipt joiner, not the serial
driver's second turn/input/socket consumer. Both use the exact same
physical ReceiptWatch implementation. There are no new state
transitions, tool capabilities or execution/transport changes.

The independent `native_resident_bootstrap_driver` links only this
composition library and its native dependencies; symbol inspection
shows `run_common_resident` and no old `run_dialogue` or
`run_common_dialogue` CLI symbol. Loaded dependencies resolve Model
Host SONAME 153 and IR SONAME 36, with no libpython. This is the same
graph that the standalone private command calls. The real independent
driver test performs socket dialogue, status, close and authenticated
restart on a private root, and verifies no tool submission.

Rebuilt the actual exception-disabled Lease-checked Release artifacts.
152 focused Native dialogue/bundle/public-launch/initial-selection
regressions passed, without skips. The independent library and both
build/relocated installed common graph paths passed the three
Valgrind-gated runtime tests (each includes a real restart). The
selected native owner, hub and installed-bundle CTest cases passed
3/3 after building the owner driver. No production activation or push.
The complete registered extension graph and public production run
remain unadmitted; extraction is not release certification.
The independent pinned legacy dialogue oracle also passed all 16
functional cases (effort, model selection, handoff, three cross-shape
routes, reset and checkpoint migration in both serial and common
graphs). Two explicit performance-only comparisons were deselected;
no new performance claim is made.

### Fresh Native root reaches the actual common Resident

Closed the missing channel configuration schema in Native
`init-storage`. The same native typed channel configuration reader
now verifies the staged empty database and supplies the coherent
desired endpoint inventory in the actual cold recovery-channel writer.
The legacy-compatible schema retains the unique kind/binding
constraint. The general inventory never reads provider-private
binding metadata or settings. The actual recovery upsert now checks
the exact affected local fields, full desired inventory and total
write count before commit, with foreign-key checking and failure
settlement. Invalid desired-state facts, ignored/re-written recovery
rows and writes to other rows refuse; unrelated data remains unchanged.

The actual independent common Resident library now starts on a
fresh private directory initialized solely by the native storage
command and native first model selection, with no Python schema
provisioning. The same existing local socket contract serves a real
ordinary dialogue, status, close and authenticated restart. The
private test verifies the persisted recovery endpoint and that the
conversation reaches the independent synthetic provider with no tool
submission. The legacy schema/profile oracle, existing configured
channel parity and startup refusal tests still pass.

The exception-disabled Lease-checked Release artifacts rebuilt.
121 focused Native bundle, fresh storage, plugin configuration,
initial selection and public launcher checks passed without skips.
No new state topology, external transport, tool surface or runtime
activation. Other configured channel providers remain unmounted,
and the full production admission remains open.
All 13 dedicated configured-channel and independent composition cases
also passed native-process Valgrind loss/error gating. The fresh-root
case initially exposed a test-side pipe backpressure during Valgrind's
post-close diagnostics; draining the process streams while joining
made both independently linked restart cases pass with zero reported
errors, without changing Native lifecycle behavior.

### Stable Native Resident Channel directory ownership

The actual common Resident composition now constructs its HubDirectory
on the resident lane, outside the local socket transport. The currently
mounted local listener receives one move-only bare Lease on that stable
value; read observations use its scoped read reborrow. The physical
adapter joins and destroys the writer before the common owner observes
final directory retirement and closes the host. An unresolved hub
generation refuses a clean close even if physical handles are gone.
The serial diagnostic adapter alone retains its own isolated directory.
No shared writer, new transport connection, tool surface or arbitrary
operation route is introduced.

The native local hub driver now binds two actual listener lifetimes to
the same stable owner and proves their monotonically allocated mount
generations and preservation of an unrelated unpublished fixture
identity. A failed physical delivery/retirement leaves the degraded
non-published directory evidence after the adapter is destroyed.
The actual exception-disabled Lease-checked Release artifacts rebuilt.
47 focused common-resident, bundle and socket checks passed without
skips (92 unrelated cases deselected). The native hub, local hub,
Resident and installed bundle CTest cases passed 4/4. Actual Jacquard
relation checks and TLC: 5 safe models plus 12 expected mutant
counterexamples, 17/17. No transition topology was changed.

The direct local hub driver passed Valgrind with zero definite,
indirect or possible loss and zero errors (200 bytes still reachable).
The four actual common graph runtime/independent-driver cases also
passed under Valgrind, including fresh Native root and installed bundle
restart. No production activation or push. General multi-provider
composition and the remaining extension graph are still open; the
one mounted adapter's exclusive loan is not a claim of multiple
concurrent writer support.

### Native cold declaration roster observation

Added the standalone `pal_native_plugin_roster` library and offline
`check-plugin-roster` command. The cold observer joins the existing
coherent persisted preference snapshot and bounded/no-follow TOML
declarations under the runtime-root lease, observes explicit enable
preferences including the boolean from retained settings, and observes
package removal status. It projects typed identity/version/module,
required plugin/port/channel declaration facts and detached dependency
order, with missing dependencies and persisted rows lacking manifests
reported separately. Duplicate identities, invalid declarations,
dependency cycles and ambiguous removal/retained status refuse.
Executable entrypoints are never returned, imported or invoked; opaque
configuration is not projected. This is a data observation, not plugin
attachment, callback routing or production activation.

The actual Release Native executable rebuilt. 61 focused cold storage,
configuration, public launch and roster checks passed with no skips.
Ten dedicated roster cases passed under Valgrind loss/error gating.
Tests compare the declaration fields and dependency relation against
the independently pinned Python manifest reader, observe all checkout
builtin manifests without loading their implementations, preserve
database bytes and refuse malformed declarations. No new runtime
topology, no deployment or push. The full Native extension graph
remains open.

### Whole standalone Native build gate after bootstrap/channel configuration

At source commit `a3c4968e` the complete configured independent Release
build (Lease checking on, Model exceptions disabled, Python live/app
targets off) rebuilt all targets and passed CTest **99/99**, including
all four shape images and the independent bootstrap installation gate.
The actual binary SHA-256 is
`a99fc7c958a35fab2db31e9e11fb308aa4d4ea044612549e467f2ff98cada54c`.
This is a local standalone artifact result, not a full production
admission. The formal inventory/relations check and selected mypy
contract check (120 source files) passed.

The architecture check initially found unreviewed reflection probes
in old transitional owners and the Python CLI handoff. The handoff
now uses the declared route and explicit argument fields, including
typed duplicate-option handling; no dynamic attribute probing
remains in `native_launch.py`. The actual public launcher/LLM CLI
suite passed 39/39 after the change. The dynamic access test still
reports 30 remaining sites in other transitional modules; its
baseline is unchanged. Other selected boundary/ownership/source
audit tests passed (28). The production source gate still reports
18 legacy construction/effect sites; no release or push is admitted.
A wider tracked isolated developer suite is being run against the
actual standalone artifacts separately; its final outcome is not
yet certified by this record.

The tracked isolated developer regression finished: 1289 passed,
277 skipped, three setup errors from the side-question fixture missing
its existing `compact_gate` import. Fixed that import and reran all
11 side-question cases successfully. Supplying the actual built
independent IR/budget/secret/redaction/HTTP/WebSocket/subscription
drivers recovered 144 formerly skipped cases (218 passed / 47
skipped in the targeted rerun). Explicitly supplying the pinned
legacy oracle checkout recovered four more wire comparison cases.

Accounting across the 1569 tracked cases (without double-counting
reruns): **1440 passed, 127 remaining skips, two not admitted by the
independent full-CLI oracle prerequisite**. The remaining skips
are 117 opt-in Python/Portal-extension tests absent from this
standalone-only build, eight nonapplicable non-Responses compact
cases, and two opt-in performance checks. The two full-CLI oracle
cases require an entirely clean source tree with matching built
artifacts; the shared worktree has an unrelated tracked edit, which
was preserved, and production Native `run` remains explicitly
unadmitted. They are not counted as passing, nor was a matching
artifact fabricated. These results certify the independent local
build/implemented functionality only, not the original complete
production graph or the four ordinary CI batches.

### Native embedding configuration commit and receipt recovery

Moved the actual offline embedding migration configuration write from the
Python line editor into an exception-disabled C++ configuration transaction.
The admitted Native catalogue owner binds the typed Portal contract once;
both planning the durable target digest and settling the post-publication
configuration use that same owner. The legacy portable path remains the
separate comparison oracle. Python receives a digest and precise operation
extent, not the replacement document. Completion records the Native
receipt's digest rather than reopening the configuration after success.

The common TOML editor preserves the legacy byte spelling for ordinary
configurations (including legacy text-mode CRLF digest semantics, edit
order, Unicode and unrelated section formatting). It validates the complete
candidate TOML against the intended changed keys and the full other table
contents before admitting it. Malformed, ambiguous or unsafe legacy line
edits refuse before publication. The standalone `embedding plan` now uses
this same editor to report the identity of the actual proposed persisted
configuration, not of an abstract patch alone.

The settlement runs under the existing offline runtime/package exclusion.
It verifies the exact planned source/target SHA-256, observes a regular
no-follow file and its unchanged identity, creates a private mode-0600
temporary, syncs it, renames, and syncs the directory. A proved target
already on disk is acknowledged without rewriting; a failed directory
sync reports unknown extent. Other configured owners must respect the
runtime lease; this is not protection against a concurrent arbitrary
manual writer that ignores the lease. There is no new state transition
topology: this is one stateless compare/replace operation inside the
existing migration workflow.

The actual standalone Release and Portal edge rebuilt. 73 focused
standalone configuration, L3, public CLI and pinned legacy-oracle cases
passed. The standalone runtime configuration CTest passed. 47 focused
Memory maintenance, Native generation and catalogue cases passed on the
rebuilt edge and supplied standalone drivers with no skips;
the actual CLI interruption cases exercise loss of the receipt both before
and after native commit and disallow the Python editor on that route.
The strict mypy gate (121 files) and 22 architecture/ownership tests passed.
All four standalone Valgrind scenarios (prepare, commit, already-committed
recovery and conflict refusal) returned zero definite, indirect or possible
loss and zero errors, with the existing 200-byte reachable IR parser cache.
No provider network request, production activation or push. The embedding
migration's journal orchestration and provider indexing/coverage facet
remain in Python; this does not claim completion of the full Memory owner.

### Actual Native offline embedding journal owner

The actual embedding migration and legacy-storage upgrade now open one
Native journal session through the admitted catalogue owner. C++ owns
the initial before-config backup, active record creation, exact
predecessor SHA-256 compare, phase transitions, record publication,
per-run audit mirror and explicit recovery. The old Python read/write
helpers remain only on the separate portable path; the admitted Native
workflow no longer calls them. The existing head/archive filenames and
JSON field representation remain readable across implementations.

The Jacquard-generated per-run relation admits Candidate, Pin, Rebuild,
Progress, Verify, Published, Finish and Note events. Each operation
checks its exact allowed changed fields, preserves the immutable run
identity, patch, profile, source and candidate, and enforces the real
catalogue/source/candidate facts. Completion also checks the persisted
target config digest. Runtime effects remain owned separately; e.g.,
the Native generation publisher still proves the actual publication.
The authority is the active head: backup is durable before head
publication; a committed head plus failed mirror is explicitly reported
as committed, and the next explicit resume validates backup, syncs the
head directory and restores the mirror before making more progress.
A lost Portal receipt never causes a second speculative error write
through the stale predecessor token. Reserved but not attached
generations remain visible to the existing catalogue retention owner;
no new speculative cleanup was added.

The actual independent no-exception driver and Release Portal edge
rebuilt. 78 standalone journal, configuration and L3 fixtures passed
including a separate pinned-legacy-read/write roundtrip. 10 actual
standalone journal fixtures ran under Valgrind with the definite,
indirect and possible loss and access-error gates, all passed. Actual
Jacquard generation/conformance checked all 48 state/event pairs.
TLC passed generated phase and bounded receipt safety models and all
three expected mutation counterexamples (unbacked head, unproved
publication and premature completion). As usual abstract topology does
not prove arbitrary run-time guards.

62 focused actual Memory maintenance, generation, catalogue and
role-memory upgrade regressions passed with the rebuilt edge and
standalone drivers. The role-memory test now patches its exact imported
module instead of resolving a detached package attribute by string,
fixing its combined-run fixture failure without a production change.
The real CLI fixtures include an archive failure after head commit and
resume with both portable journal helpers forbidden, interrupted
configuration before/after commit, and a lost Portal acknowledgement.
The strict mypy gate (122 files), 22 architecture tests and repository
formal inventory passed. No production activation, remote push or live
model/embedding request. The provider/index execution and high-level
migration orchestration, and the full standalone resident composition
remain open; this is the completed durable journal owner, not a claim
that the entire Memory service is migrated.

### Actual Native embedding resume with a scoped provider facet

The admitted offline migration and upgrade now hand one scoped
SQLiteVec index facet to the C++ resume coordinator. The actual
coordinator owns journal recovery, abandoned fence recovery, source and
config observation, native candidate snapshot/reservation, the
inventory-driven bounded refresh loop and progress receipts, native
numeric vector/identity/primary-coverage verification, publication,
configuration settlement and terminal journal acknowledgement. It also
closes the provider repository before acquiring the native publication
writer exclusion. This is the same actual owner used by the
independent recovery driver, not a diagnostic reproduction. Native
resume refuses a missing provider on an unpublished candidate and does
not open one after catalogue publication. The old portable Python
resume cannot accept Native storage.

The existing SQLiteVec implementation provides open, prepare, refresh,
representative retrieval and close through one typed Portal callable.
It owns the provider-specific index and model digest behavior, not
migration decisions. The C++ owner evaluates actual inventory and
requires decreasing pending work; it validates vector dimensions,
profile fields, nonzero finite values and complete canonical primary
coverage. The native publication owner rechecks that proof under the
exclusive candidate writer fence after retrieval and proves the
source/candidate content digest. Its other existing content-only
publication contract remains separate and explicit. The native receipt
keeps journal, snapshot/reservation, seal/publication, config and
recovered-fence extents separate.

The actual exception-disabled standalone driver, independent Native
executable and Release Portal edge rebuilt. 83 standalone journal,
configuration, L3 and resume cases passed; 67 actual focused Memory,
generation, catalogue, role-memory and callback ownership cases
passed. These include failure after a catalogue commit, config-before/
after-rename recovery without provider reopening, interrupted batches
without recomputing the completed batch, pinned Ollama fallback
identity using intercepted fixture transport, zero vector refusal,
and corruption after provider retrieval refused by the publication
fence. The shared inventory projection now has one implementation.
Mypy (124 files) and 22 architecture/ownership checks passed. The
existing generated Jacquard relation and actual TLC safety checks
passed again, including all 48 relation observations and three
expected mutants. No new state topology.

All five standalone resume cases passed with Valgrind definite/
indirect/possible-loss and access-error gating. The full actual Python
provider/Portal regression under unsuppressed Valgrind passed its
functional assertion but **did not pass the whole-process loss gate**:
4,004,318 bytes definite, 1,902,052 possible, zero indirect, compared
to the separately executed portable Python regression with the same
extension loaded (3,647,650 definite, 1,885,785 possible, zero indirect).
Two possible-loss records in Python allocation stacks included the new
callback frame (56 and 2,408 bytes); no definite-loss record included
that frame, and no invalid-read/write/uninitialized diagnostics were
reported in the new full-path log. The import-only minimal Python
baseline also reports loss. In isolated actual Portal calls with no
third-party provider imports, one versus 32 complete callback/refusal
lifetimes had *identical* Memcheck counts (165,175 definite,
432 possible, zero indirect, 172,777 reachable); every callback
returned to its initial Python reference count and was collectible.
The extra minimal baseline allocations were in Python frames, not
growing per callback. This is evidence against a retained native
callback, not a certification of whole-process Python provider leak
freedom; the unsuppressed full-path discrepancy remains open. Logs
are retained in the private full build directory under
`embedding-resume-*-memcheck.log`. No suppressions were added.

Initial plan/run declaration assembly is still performed at the
existing cold Python CLI/upgrade edge before the Native journal start;
the actual provider/index implementation remains a plugin facet.
The independent full resident composition and release acceptance
remain open. No online provider request, production activation or push.

### Native embedding declaration, upgrade admission and provider configuration

The actual `migrate`, `resume` and legacy embedding-upgrade operations
now enter the same native coordinator (Portal capability revision 2).
C++ reads the exact bounded/no-follow patch file, validates the typed
settings and URL fields using the standalone planner's shared libcurl
URL policy, renders the actual target config, allocates the run
identity, observes the source and commits the initial journal. A
build without that parser must refuse URL edits; no Python validation
fallback is selected. Resume checks the rendered durable target
digest again before any candidate allocation/provider open. The
native legacy upgrade also checks actual generation/monolithic
embedding provenance, owns the incomplete-run and remote-only
admission, and returns a distinct no-work receipt without obtaining
a provider.

The provider facet receives the exact resolved nine-value
configuration DTO; it does not reload or merge Python configuration.
Its cold description produces the actual provider identity without
network I/O. The caller-bound Memory storage owner now comes from one
shared offline factory for both `pal memory` and the Memory portion
of `pal setup --upgrade`. A selected Native owner includes the
generation importer and catalogue contracts; an invalid Native ABI
refuses rather than retrying through portable Memory. Actual
generation and monolithic upgrades exercise this entrypoint.
The portable declaration/resume explicitly reject Native storage.
No change to unrelated setup domains or new lifecycle topology.

The actual standalone executable/driver and Release Portal edge
rebuilt. 95 focused standalone journal, configuration, L3 and
start/upgrade cases passed, including invalid/duplicate and non-follow
patch inputs, shared URL refusal, changed durable target digest,
actual candidate reservation, and explicit no-work upgrade. All 17
standalone coordinator fixtures passed the Valgrind definite,
indirect, possible loss and access-error gates. 138 actual focused
Memory, generation, catalogue, role-memory, setup, endpoint and CLI
regressions passed with the rebuilt edge and independent drivers.
The Native start and resume regression forbids the old Python
configuration, declaration, orchestration and verification helpers;
the actual DTO order is verified with nondefault provider tuning.
A second migration preserves the previous run archive and source pin.
Mypy 125 source files and 22 architecture checks passed, as did
repository formal inventory and actual Jacquard relation/TLC checks
(all 48 observations, two safe models and three expected mutants).

The initial Python dictionary DTO converter showed small CPython
key-name definite-loss records on the new callback stack in minimal
Memcheck. Replaced that converter with a fixed typed tuple. On the
final artifact, the one-versus-32 actual scoped declaration/callback
lifetimes had zero loss records on the new callback stack and zero
access diagnostics; every callback was released. The interpreter
still reports unsuppressed definite/possible loss (245,617/432 and
245,544/505 bytes respectively, identical combined 246,049 bytes,
zero indirect); these are not growing with callback cycles. No
suppression added. This does not certify the full third-party Python
provider process, whose preceding unsuppressed Memcheck discrepancy
remains an open release gate.

This closes the admitted offline embedding migration business owner
and setup's Memory handoff. Provider-specific vector/index and
embedding calls remain the existing extension facet. The complete
resident Memory service, other configuration controls and formal
production bootstrap are not thereby claimed complete. No live
provider request, activation, push or remote CI.

### Actual human prompt-debug command on the common Native resident

The committed native human route registry now includes `/log [start|end]`.
Both the direct human session and the physical common Resident socket
settle it against the single DialogueOwner setting. The setting is
ephemeral, defaults off on startup and is captured when each ordinary or
side-question generation opens. Invalid arguments are ordinary human
refusals, not a fatal stdin failure. The same command registry is
reported through the actual configuration socket. No command text,
setting or owner annotation enters the model semantic request.

On the existing FF model lane the private, opt-in diagnostic sink sees
the actual projected semantic request (including the retained prefix)
and the observed terminal generation value. The normal disabled path
does not materialize or encode L. The diagnostic JSON strips owner
metadata, opaque replay payloads and image sources; it never receives
HTTP headers or access credentials. The local file destination is
`PAL_LOG_ROOT/pal.log` (default `/tmp/pal/pal.log`), with an owned
non-follow directory and private, regular, singly linked file. An
unsafe or unreadable destination produces a typed diagnostic and a
safe stderr message, **not a new LLM preparation/admission gate**.
The actual generation and submission extent are retained independently.
The owner-loop path performs no filesystem operation for this logging;
the opted-in model lane file append itself is synchronous. No lifecycle
topology was added or changed. Model host SONAME is now 154 for the
changed native receipt/command value layout; Shape and assembly contracts
are unchanged.

The independent Release exception-disabled executable and dialogue
driver rebuilt. Seven actual focused regressions passed, including
direct command admission, the common local socket, concurrent side
questions, control configuration, reset and streaming. The three native
dialogue restore/passive-clock CTests passed. The common socket fixture
checks default-off, explicit start/end, invalid syntax, actual retained
semantic request and outcome on disk, unchanged cache prefix and
diagnostic file, cold restart, and symlink refusal which neither touches
the target nor obstructs the generation. A separate rerun asserted the
safe stderr diagnostic. Both common socket cases (ordinary and parallel
side) also passed Memcheck, four actual host lifetimes: zero definite,
indirect or possible loss and zero reported access errors without
suppressions. Raw log:
`build/native-resident-cutover-direct/prompt-debug-final-memcheck.log`.

This is the native ordinary/side prompt and observed model outcome
diagnostic. The distinct final delivered-reply record, explicit/automatic
compact diagnostics and extension/Bunshin log notification are not
claimed migrated by this change. The production source gate still
identifies 18 old Owner sites. No production activation, provider
network use, push or remote CI.

### Actual Native Memory Review business coordinator

The selected Native review store now requires coordinator ABI 1 in
addition to its existing storage ABI 2. The actual MemoryReviewService
stage, pending selection, get/resume, apply/submit and commit operations
enter the same C++ coordinator linked into the exception-disabled
standalone driver. Native owns the canonical proposal hash, stable
batch identity, exact route comparison, current durable revision,
candidate decision and authorization digest, provider lookup ordering,
source verification requirement, transaction settlement and replay of
an already committed receipt. It uses the existing FF SQLite owner and
generated operation/transaction/ReviewState relations. There is no new
state topology or duplicate provider mutation path.

The narrow Portal facet conveys the existing selected provider's
receipt lookup, original source verification, and source-aware batch
commit. It preserves the exact port across verification and submission,
retains the provider's failure notice and distinguishes refused from
unavailable callback results at the Python boundary. It cannot approve
a batch, bypass the provider's forgotten-source fence, or decide to
retry. The original Python helpers remain for the explicit portable
store, not as a fallback for a failed Native operation. Legacy payload
and channel presentation conversion remain facade responsibilities.
The scoped C++ caller releases the interpreter during native storage
work; only the synchronous provider facet reenters it.

The actual rich Release Portal edge rebuilt, and the independent
exception-disabled, Lease-checked coordinator driver compiled.
226 focused actual review, native store/state, Memory, catalogue,
maintenance and actual bootstrap regressions passed; one portable
parameter intentionally skips the Native-only ownership test.
The new tests forbid all former Python state/transaction/digest
orchestration during actual stage through commit. Native crash-after-
provider-commit tests now inject an actual SQLite settlement failure
rather than hooking the retired Python save helper; durable recovery
checks mismatching receipt hash refusal, no repeated provider write,
and the existing forgotten-source check. Exact route refusal, busy
provider, authorized source validation and wide opaque source roundtrip
are exercised by the standalone driver and real provider fixtures.
Three native Review CTests passed. 22 selected architecture checks and
mypy (125 source files) passed. The new Review facade contains no dynamic
access probes; the repository-wide unrelated reflection baseline is
still not clean. Actual generated relation checks and TLC passed six
positive models and nineteen expected mutant counterexamples (eight
ReviewState and eleven Store/Operation mutants); no new topology.

The standalone coordinator passed Valgrind with zero definite,
indirect or possible loss and zero access errors (200 bytes of the
existing Lease registry reachable). The actual isolated CPython/Portal
coordinator ran one and 32 complete scoped callback lifetimes under
unsuppressed Memcheck: both reported zero definite, indirect or possible
loss and zero errors; every callback returned to its initial reference
count and was collectible. These are minimal callback tests, not a
whole-process certification of the separate third-party provider
runtime. Logs: `build/native-resident-cutover-direct/review-coordinator-*`
and `build/native-resident-cutover-full/review-coordinator-callback-*`.

Native now owns the core Review business operation, but the complete
independent Resident still lacks the authenticated Memory Review
channel ingress and selected live provider composition. The production
source gate still identifies 18 old Owner sites, and the full run
admission remains open. No push, remote CI, or live activation.

### Actual native plugin bundle and preference persistence

The selected Native bootstrap now binds PluginData ABI 1 at the cold
passive-capability boundary and opens one data owner only after the
configured database exists. The actual PluginHost consumes the same
FF lane through two small Portal facades: detached bundle records and
the existing enabled/retained preference namespaces. Its portable
Peewee repository and SQLite preference adapters are neither created
nor called in the selected Native path. The owner persists declaration
refresh, configuration and observed load/attachment records using fixed
typed operations and bound SQL values. It returns detached values with
explicit committed/rolled-back/unknown storage extent. Existing opaque
configuration and arbitrary-width integers survive a durable handoff.
Missing database/schema and malformed post-write records refuse without
creating replacements; a failed post-write projection rolls back.
No generic SQL, arbitrary route, plugin invocation or authorization
operation is exposed.

The storage owner is intentionally distinct from the extension code
and lifecycle decision owner. No plugin activation logic, authority,
tool surface or Sidecar boundary changed. The native data lifetime
extends through the actual resident's plugin/channel/module shutdown,
and only then releases the FF lane. The explicit portable runtime and
offline package-uninstall data path remain separate.

The actual rich Release Portal edge and independent exception-disabled
Lease-checked driver built. 258 focused actual Native bootstrap, plugin
data, package/portable repository, lifecycle and architecture tests
passed, with a subsequent actual bootstrap test also forbidding
construction of the portable storage adapters. The data-only
standalone CTest passed. The same mutation sequence and detached
records match the original Python repository; an actual SQLite
trigger introduces a malformed post-write row to demonstrate rollback,
and portable/native durable handoff preserves configuration. The
plugin data owner and its two facades have one identity at actual
bootstrap and release at runtime shutdown. Mypy covers 126 files,
including the new typed facade. No new state topology; the existing
generated module lifecycle/publication relation and actual TLC checks
passed six positive models and nine expected mutant counterexamples.
Formal inventory also passed.

The standalone plugin data driver passed unsuppressed Valgrind with
zero definite/indirect/possible loss and zero access errors (200 bytes
of the existing Lease registry still reachable). One and 32 complete
actual CPython/Portal data-owner lifetimes also reported zero loss in
those categories and zero errors, without suppressions. These are
data-owner checks, not whole-extension-runtime leak certification.

The independent complete production graph, plugin lifecycle business
owner and extension composition are still open; the production source
gate still detects 18 old construction/effect sites. No activation,
push or remote CI.

### Actual native endpoint configuration and startup data-owner transfer

The selected Native bootstrap now binds ChannelData ABI 1 before
provisioning. One typed FF owner consumes the established channel
endpoint table and its unique binding constraint. Its fixed operations
own partial upsert/defaults, lookup/list, persisted enabled/detached
facts, and atomic shallow binding metadata merge. Omitted versus
explicitly null nullable fields have distinct typed representations.
Provider-private JSON content remains opaque and preserves arbitrary
width values; the merge retains member lexemes rather than routing
numbers through binary64. Duplicate binding and malformed post-write
row failures roll back the full SQLite transaction, retaining explicit
storage extent. The port contains no transport invocation, reply
authority, new channel authorization or model operation.

Actual cold native open_runtime transfers the exact selected repository
to the actual ChannelEndpointProviderManager and channel introspection
facade. Both existing and fresh private roots use that owner for the
recovery endpoint/default record; an already configured recovery binding
retains its original endpoint identity. Direct composition also creates
one Native endpoint owner. The data owner stays alive until complete
resident shutdown; no portable row owner is created or called in
the selected Native startup. Explicit portable setup remains separate.
The prior PluginData FF storage lane is now a shared typed fixed-storage
lane, not an additional business owner; the PluginData ABI and
behavior are unchanged.

The actual rich Release Portal edge and the two independent
exception-disabled Lease-checked data drivers rebuilt. 96 focused
actual channel/plugin data, native bootstrap, provider fixture, local
runtime, and architecture tests passed. Both CTests passed, including
the transactional unique-binding failure, malformed post-update rollback,
concurrent disjoint metadata merges and portable/native value handoff.
Two actual public-style private open_runtime fixtures (fresh and
preexisting) forbid all portable endpoint repository construction/
operations, assert a single exact owner in the real manager and
verify its shutdown. The new owner is not merely a diagnostic helper.
Mypy passed 127 source files. The existing generated Hub and Delivery
relations and actual TLC passed seven positive models and eighteen
expected mutant counterexamples; no new lifecycle topology.

Both independent data drivers passed unsuppressed Valgrind, as did
one and 32 complete actual CPython/Portal endpoint-owner lifetimes,
with zero definite/indirect/possible loss and zero reported access
errors. These are data-owner checks, not full provider-runtime leak
certification. Logs under
`build/native-resident-cutover-direct/*-data-shared-lane-memcheck.log`
and `build/native-resident-cutover-full/channel-data-portal-*-memcheck.log`.

Channel transport and provider lifecycle logic remain at their existing
boundaries. The independent complete production graph/source gate
remains unadmitted with 18 legacy construction/effect sites. No
production activation, push or remote CI.

### Actual native human scope identity and slash event grammar

The selected Native passive startup now binds the human scope codec and
typed event grammar in addition to the existing command lexer/registry.
The actual ChannelIngressCompiler, ControlEventHandler and Core delivery
binding consume the same admitted scope resolver. C++ owns explicit
target scope priority, named identity merge, Unicode whitespace
normalization and scalar fallback SHA-256. Only fixed named identity
facts cross the ordinary path; a separate typed needs-scalars receipt
requests the fallback spellings when needed. Named routes do not
serialize unrelated user content or provider metadata. The language edge
preserves Python's value spelling/Unicode JSON codec (including wide
integers and historical nonfinite scalar tokens), and retains the
original merged key conversion for fallback. There is no new model
metadata or permission source.

The actual native ControlPlane now consumes one typed human-event
grammar result for structured argv and raw text commands. The event
grammar chooses the path, normalizes and reconstructs the actual raw
text; its native gate accepts only channel slash events. Ordinary user
text, non-channel sources and model output cannot enter that command
path. The existing native event provenance admission and registered
parser/action ownership still apply. Domain-specific and generic
interaction callbacks are not changed by this migration.

The independent exception-disabled protocol driver and rich Release
Portal edge built. 138 focused scope/lexer/control/admission/native
bootstrap regressions and 124 broader control/event/pending/transaction/
actual runtime/architecture regressions passed. The independently pinned
legacy process matched all 240 deterministic scope fixtures. The local
portable oracle also matched 320 generated scope examples and the
existing 500 generated slash text examples, including Unicode,
structured tokens, wide numbers, arbitrary user text and fallback hash.
Tests verify named scopes do not materialize unrelated scalar payloads,
the actual ingress retains routing outside semantic message metadata,
and the exact admitted scope resolver reaches both actual channel and
control adapters at bootstrap. Native grammar rejects non-channel
slash and ordinary user text. Mypy passed 128 source files.

The standalone CTest passed and its unsuppressed Valgrind run freed all
heap blocks with zero access errors. One and 32 complete actual Portal
protocol call lifetimes separately reported zero definite, indirect or
possible loss and zero errors, without suppressions. This is a pure
value/grammar contract, not a new state machine or modified Jacquard
relation. The complete independent production resident/source gate
remains unadmitted with 18 transitional construction/effect sites.
No production activation, push or remote CI.

### Semantic Compact prompt-debug ownership

Explicit Compact, confirmed model-handoff semantic Compact and the actual
common Resident automatic semantic Compact now consume the existing Native
prompt-debug setting at admission. Automatic Compact inherits the setting
captured by its open ordinary turn; it does not re-read a mutable flag when
the budget continuation resumes. The exact retained semantic request and
observed provider terminal outcome use the same Model FF lane sink as an
ordinary generation, with the same response identity and submission extent.
A rejected continuity candidate is still an observed response, not a
successful installation. Disabled logging does not materialize debug
payloads. No provider request, history/installation authority, retry or
cancellation transition changes.

An unsafe debug destination remains a diagnostic-only failure: explicit
Compact and handoff presentation report it separately, and automatic Compact
retains it across the resumed ordinary opening. No new lifecycle state or
Jacquard relation was introduced. Provider-opaque Compact diagnostics and
the separately delivered final reply record remain unimplemented.

The independent exception-disabled executable and dialogue owner driver
rebuilt. 29 focused Compact, ordinary and side-question integration
regressions and three dialogue/clock CTests passed. The explicit CLI fixture
exercises default-off, opt-in rejection and successful installation, paired
request/outcome identities, private file permissions, opt-out and symlink
refusal without mutation of the target or interference with Compact. The
actual common Resident socket fixture exercises automatic semantic Compact
success and candidate refusal, exact frozen L versus active R in the logged
request, and the subsequent ordinary generation using the installed epoch.
All three focused cases also passed unsuppressed Valgrind (zero definite,
indirect or possible loss and zero reported access errors; reachable
process-exit timezone/loader allocations remain). Log:
`build/native-resident-cutover-direct/semantic-compact-debug-memcheck.log`.

The complete production composition/source gate is still unadmitted.
No production activation, push or remote CI.

### Actual native generic human interaction grammar

The same cold-bound human command lexer now requires interaction grammar
ABI 1. The actual selected Native ControlPlane consumes the typed button
key classification and generic action decoding receipt. Native owns
normalized required header fields, scope default, nested versus flat
argument selection and the reserved header exclusion set. Only header
spellings and argument-name facts cross Portal. The facade retains the
original opaque value objects and exact argument positions; it neither
serializes arbitrary provider payloads nor re-runs the old generic
parser. Registered interaction parsers and command aliases retain their
exact original precedence and callback interface. The existing actual
human button context, authenticated ingress, action generation binding
and owning domain authorization are unchanged. There is no model-visible
command or newly admitted operation.

The Release Portal extension and exception-disabled standalone protocol
driver rebuilt. 61 focused native grammar, scope and registry cases
passed (including real startup with the portable decoder forbidden and
mandatory contract binding), plus 200 control, model switch, cache
reminder, socket and architecture regressions. The independent pinned
legacy process matched all 240 deterministic interaction cases; the
generated portable oracle matched 300 additional value combinations.
Examples retain non-ASCII/opaque argument keys, arbitrary-width values,
original objects, malformed header refusals, authoritative interaction
context and exact parser withdrawal. Mypy passed 128 source files. No
state-machine topology was added or changed.

The standalone protocol CTest passed. Valgrind reported all standalone
heap blocks freed and zero access errors. Actual CPython/Portal calls in
1 and 32 cycle process lifetimes both reported zero definite, indirect
or possible loss and zero errors, with 36 bytes under Valgrind's default
suppressions and the same reachable interpreter/image allocations in
both cases. Logs:
`build/native-resident-cutover-direct/interaction-grammar-memcheck.log`,
`build/native-resident-cutover-full/interaction-grammar-portal-*-memcheck.log`.

The full independent production composition remains unadmitted.
No production activation, push or remote CI.

### Actual native committed model cache reminder observation

Native Model host SONAME 155 binds the new catalogue reminder contract
at cold startup. Both the actual transitional Native catalogue and the
independent C++ persisted-catalogue compiler preserve the selected SO's
already validated cache mode and detached observer binding identity.
The transitional cold converter retains the established Python
observer identity spelling; the independent cold compiler constructs
its process-local identity from the persisted endpoint/model/provider/
shape/URL (ASCII provider-ID case folding). Ordinary inspection no
longer resolves a shape or model cache policy in Python, reconstructs
a hash, or materializes all catalogue entries. The existing Model FF
lane observes the committed selection and bounded reminder book in
one read-only operation. Absence, disabled mode, missing observation,
expiry, stale/busy generation and typed refusal remain distinct. No
new provider request, paid-action admission, cache guarantee or
lifecycle topology is introduced.

The real Python Native LLM facade now uses that exact operation. Tests
forbid active endpoint resolution, inventory reads, Python mode policy
and the former tracker snapshot call. They exercise actual stored
observations, unrelated scope isolation, expiry/renewal, selection of a
disabled endpoint, return to the prior observation, malformed candidate
refusal, rejected replay-affecting URL edit and committed policy refresh.
The independent persisted-catalogue host fixture with the actual selected
images and a private SQLite root matched the legacy binding codec for
the declared ASCII provider and consumed an observation under the
committed endpoint without a Python process or provider request.
This is a read-side owner cutover, not a claim that independent
generation already captures all reminder/paid keepalive observations.

The rich Portal extension, independent exception-disabled Model host,
catalogue driver and actual standalone Resident executable rebuilt.
112 selection/cache/reminder tests passed (an old fixture image was
rebuilt after its ABI mismatch), 140 broader model settings/endpoint/
control/actual native runtime and architecture tests passed, one
pre-existing skip, two independent persisted-policy tests passed, and
17 actual CLI/cache/compact/refresh/socket regressions passed. Catalogue
CTest passed; mypy passed 128 files. The native state topology is
unchanged, so no new Jacquard/TLA relation is claimed.

Valgrind for the standalone catalogue driver and actual cold Model host
reported zero definite/indirect/possible loss and zero access errors,
without suppressions (reachable loader allocations remain). The raw
CPython/Portal owner query fixture separately checked one and 32 host
lifetimes: identical reachable/default-suppressed allocation totals,
zero reported definite/indirect/possible loss, and zero reported
access errors. Default suppressions were 232444 bytes; these are
not a full provider-runtime memory certificate. Logs:
`build/native-resident-cutover-direct/catalogue-reminder-{host,driver}-memcheck.log`,
`build/native-resident-cutover-full/catalogue-reminder-portal-*-memcheck.log`.

The real standalone artifact was rebuilt and the source gate still
refuses 18 transitional construction/effect sites. No production
activation, push or remote CI.

### Ordinary Native generation produces its cache observation

The independent Native bound-human generation now owns the actual
ordinary cache-reminder capture as part of the existing Model stream
and usage settlement. The source is the committed catalogue binding;
it contains only observer identity and the generic cache-lifetime
descriptor input. The opening receipt supplies the physical shape's
estimated context and requested cache-point TTL facts when available.
For an unmarked shape without such evidence, the already measured
Native preflight estimate is retained as a local estimate (not a
claim of exact legacy wire-span token equivalence). Provider-reported
input counters, including an explicitly reported zero, take
precedence. The physically joined successful ordinary resident
response publishes one bounded observation. Side-question, Compact
and failed responses cannot replace it. No history is rescanned and
no additional provider request or paid cache action is admitted.

Lifetime policy reads the exact still-pinned assembly of the joined
physical stream, not the current image pathname. The registry uses
the existing dynamic-call guard and caches only the validated
data-only descriptor per actual image generation and full query key.
There is no new service pin in the cache, no new image lifetime
topology and no public Shape/Model host ABI layout change. A private
test deployment removes the assembly pathname between the provider
terminal receipt and physical join; the existing image generation
still supplies the lifetime descriptor. Diagnostic failures are
reported separately from the successful model outcome.

The exception-disabled standalone host and Resident executable and
the rich Portal extension rebuilt. The actual four-request loopback
fixture proves no premature observation, provider usage, exact
selected lifetime override, side isolation, absent-usage estimate,
failure isolation, pinned-image descriptor behavior and no extra
requests. The standalone catalogue driver checks physical marker/
economic TTL conversion and missing-versus-zero usage. 444 rich
model-host, selected-policy, cache and actual runtime regressions
passed. The additional independent Compact/socket/endpoint-policy
focused set passed, as did five model catalogue/registry/host CTests.
The actual four-request fixture passed Valgrind with zero definite,
indirect or possible loss and zero access errors without suppressions
(528 bytes reachable loader state). Log:
`build/native-resident-cutover-direct/human-reminder-pinned-memcheck.log`.

The transitional invocation adapter still records its existing
observations; independent plugin timer/card orchestration, paid
renewal and the full production composition remain unfinished.
No production activation, push or remote CI.

The existing generated Model Registry / stream / generation relations
also passed their actual TLC regression suite: 84 positive model
checks and 261 expected mutant counterexamples. The new descriptor
read consumes the already-admitted image pin; these are conformance
and lifecycle checks, not a formal proof of arbitrary SO payload policy.
Log: `build/native-resident-cutover-direct/human-reminder-registry-tlc.log`.

### Committed cache configuration includes the live native observation

The independent resident's actual configuration socket and both CLI
frontends now expose the bounded cache observation together with
the four persisted cache settings. One Model FF lane command
returns the configuration receipt and observes the committed
endpoint at the same owner boundary. A refused observer is reported
separately from settings transaction extent; it cannot masquerade
as an ineligible cache or roll back a successful configuration.
The direct existing Python plugin settings contract is unchanged.
Model host SONAME advances to 156 for the changed asynchronous
receipt layout. No new state transition or provider call is added.

The actual common configuration socket fixture checks no-success
state, joined provider usage, stable observation epoch, monotonic
remaining TTL, both public CLI frontends and a physically joined
settings transaction during shutdown. Provider request count remains
unchanged. The independent human-host fixture checks the typed
receipt; its stale command roster now includes the existing /log
route. Independent and rich Portal builds both link SONAME 156.
The focused native checks passed 17 pytest cases and three CTests;
122 rich settings/selection/cache tests passed with one skip.
Actual common configuration socket dogfood under Valgrind passed,
with zero definite/indirect/possible loss and zero access errors
without suppressions (3523 bytes reachable). Log:
`build/native-resident-cutover-direct/cache-observed-control-memcheck.log`.

Timer/card/keepalive ownership is still not mounted by the
independent resident. The configuration response explicitly retains
`activation=on_start` and `timer_owner=not_mounted`; live
observation is not a claim of live timer activation. The source
gate still refuses 18 transitional construction/effect sites.
No production activation, push or remote CI.

### Provider-opaque Compact prompt-debug ownership

The actual Native opaque Compact program now carries the opt-in
debug identity only on its existing explicit physical submission
credit. It uses the detached, already measured source projection on
the Model FF lane; description, source count, successor count and
disabled logging do not emit a diagnostic or materialize history for
debug. The request uses the existing private semantic diagnostic sink.
The joined opaque outcome records its exact response identity,
submission extent and observed proposal/refusal/cancellation, not
opaque output bytes, marker, provider diagnostics, or raw replay.
A provider proposal is not asserted to be an installed candidate.
An immediate physical preparation refusal has an observed refusal
record. Diagnostic sink errors remain separately reported and do
not change submission or installation authority.

The existing Native Compact program and generated transition relation
are unchanged. The async model host receipt/command ABI advances to
SONAME 157. The independent executable and rich Portal extension
both rebuilt and link that version.

Nine actual opaque Compact CLI regressions and seven adjacent native
dialogue/Compact regressions passed, with unchanged provider operation
count and wire comparison. The fixture checks a provider refusal,
a proposal with rejected successor, a later installed candidate,
matching request/outcome identities, redaction of the previously
committed opaque window, private file permissions, default-off on
restart, and a refused symlink destination during both a rejected
candidate and a successful installation. Three dialogue CTests and
149 rich Compact/model settings regressions passed (one skip).
The actual provider-refusal and unsafe-destination cases also passed
Memcheck across five host lifetimes with zero definite, indirect or
possible loss and zero access errors without suppressions. Raw log:
`build/native-resident-cutover-direct/opaque-debug-memcheck.log`.

This closes opaque Compact's diagnostic branch; the distinct final
delivered-reply diagnostic and complete production owner composition
remain open. No provider-network calls, production activation,
push or remote CI.

### Ordinary Resident final reply diagnostic at the actual outbox boundary

The common Native Resident now logs the final ordinary reply only
after its existing exact terminal Reply effect obtains a local outbox
or stream acceptance. This matches the legacy queued-reply boundary;
the record explicitly identifies the local acceptance, not guaranteed
physical transmission or human reading. The setting travels in the
already-admitted sealed round receipt and is not re-read at delivery.
The canonical final body is logged once, including previously
presented preview text; failed or interrupted previews are not final
replies. An outbox refusal skips the record.

The opt-in diagnostic runs through a constexpr FF blueprint with a
libuv file-work awaitable. Its input is owning text and identity
values, not a history/model pin or channel authority. The existing
reserved Reply effect retains the exact acceptance until the
diagnostic joins; a diagnostic failure cannot replace it with a failed
generation or an outbox refusal. The receiver is a copyable FF handle
to the stable owner, which owns the single reserved result; no shared
ownership, mutex, or new state machine is introduced. A detach
attempt while Reply is outstanding refuses. The private sink appends
each record in a single write, refusing partial writes instead of
interleaving a retried fragment with another writer's successful
record. No new Model ABI layout or request occurs.

The actual standalone binary and dialogue driver rebuilt with the
exception-disabled configuration. Fifteen focused common Resident,
streaming, Compact and dialogue regressions passed; three dialogue
CTests passed. The socket fixtures verify exact ordinary reply text,
one record when preview is declined but final accepted, absence of
a final record for failed/interrupted previews, correct normal/side
isolation, continued successful replies with an unsafe diagnostic
destination, and no diagnostic changes when disabled or after restart.
Three actual socket cases under Valgrind passed across five host
lifetimes with zero definite/indirect/possible loss and access errors
without suppressions. Log:
`build/native-resident-cutover-direct/reply-debug-memcheck.log`.

This is the actual common Resident ordinary Reply effect; the separate
direct dialogue harness, extension callback and Bunshin presentation
paths are not claimed migrated. It preserves the existing generated
turn topology and effect reservation, not a new formal lifecycle.
Source gate still has the 18 transitional Owner sites; no production
activation, push or remote CI.

### Independent Channel owns the actual local human route publication

The physical common Resident socket now publishes the accepted,
nonempty normalized human envelope's return route through the existing
exception-disabled `channel::UserRouteOwner`. The exact configured
socket endpoint identity, process-unique peer session identity, external
request correlation, and legacy scope spelling are detached values.
They never enter the model request or semantic History. The existing
`channel/last_user_route.json` schema and atomic private-file publication
are reused, without a second persistence format or Python conversion.

One reserved ingress owns a constexpr FF/libuv file-work flow. The
worker owns only root and route values; the root loan and reserved
ingress ensure publication order, without retaining a channel pointer
in the worker or allowing another write to overtake it. The owner loop
continues joining physical output and other admitted receipts meanwhile.
Only the exact successful route receipt dispatches human work; a failure
returns the typed code/system/extent/cleanup to that route without
submitting generation. A post-rename durability failure retains its
committed extent. Configuration admissions do not overtake a reserved
route publication. Stop drains a reserved publication and refuses the
associated human work rather than dispatching after stop. Immediate
interruptions retain their exact original main/side route across the
file await, so a completed main turn cannot redirect the stop to an
unrelated side question.

The generated existing LocalResidentTextPhase remains the phase
authority. The new bounded guard refinement
`LocalResidentUserRouteSafety.tla` models exact receipt, single
reservation, publication-before-dispatch, no post-stop dispatch,
no interrupt redirection and drain-before-close; the actual focused
relation/TLC suite checked six positive models and 34 expected
mutant counterexamples, including seven new negative cases.
Log: `build/native-resident-cutover-direct/route-publication-final-tlc.log`.

The independent executable rebuilt. Sixteen actual native dialogue/
common Resident/socket focused tests, five native channel/dialogue CTests,
and 65 existing rich route/persistence tests passed. The common
Resident fixture reads the new file through the legacy reader,
verifies two distinct stable peer scopes, exact correlation and
configured endpoint, private permissions, immediate status and
ordinary route ordering, real rename refusal with cleanup and
no provider submission, recovery, and absence of route metadata
in provider wire. Two actual socket cases under Valgrind passed
across four host lifetimes with zero definite/indirect/possible loss
and zero access errors without suppressions. Log:
`build/native-resident-cutover-direct/route-publication-memcheck.log`.

The independent publication does not mount a general plugin callback,
read-side route service, other external provider, Memory Review
card, or general channel delivery authority. Those remain composition
work. No production activation, push or remote CI.

### One Native plugin dependency planner for the live Host and cold roster

The actual selected Native PluginHost now delegates its dependency
ordering, attached/cleanup-owned dependent closure, and manifest/port
blocker decisions to a typed C++ planner via the existing Portal data
binding. The same implementation replaces the independent cold roster's
separate graph traversal. It preserves the legacy ordered DFS results,
missing dependency identities, attached-only filter semantics (including
traversal through detached intermediates), ordered deduplicated blockers,
and cycle refusal. The iterative traversal avoids recursive stack growth;
dependent traversal deduplicates visited vertices even if a cycle
contains only detached intermediates.

This is a pure detached graph/value authority, not plugin loading or
callback invocation. The Host supplies current declaration and
attached-or-cleanup-owned membership facts; its opaque payloads never
cross the graph boundary. Native bootstrap requires planner ABI 1
alongside plugin data ABI 1, with no per-query fallback. The portable
legacy owner remains an independent comparison. No new lifecycle state
machine or generated relation is introduced. Extension load/cleanup,
generation ownership, publication receipts, and the complete independent
plugin composition remain open.

The actual standalone exception-disabled executable, plugin-data driver
and rich Portal extension rebuilt. Twenty-one independent cold roster/
preference cases passed. The actual Portal/Host differential covers 100
random declared DAGs, Unicode identity order, attached-only closure,
missing dependencies, cycles, duplicate facts and malformed converter
inputs; a 4096-node chain passed in the native driver. The real
local fixture plugin bootstrap/detach/reattach exercises all three
planner operations and checks dependency cleanup/start order.
The actual selected Bootstrap also observes native planner invocation.
188 focused plugin lifecycle, native storage and bootstrap regressions
passed; the amended five graph/data tests and native CTest passed.
Mypy passed 128 source files.

The native driver passed Valgrind without suppressions and with
zero definite/indirect/possible loss or access errors. The raw Portal
edge separately exercised 32 owner lifetimes and 2048 planner calls:
zero definite/indirect/possible loss and zero access errors
(574678 reachable bytes, 36 suppressed bytes; CPython/loader state
is not certified leak-free by this check). Logs:
`build/native-resident-cutover-direct/plugin-dependency-memcheck.log`,
`build/native-resident-cutover-full/plugin-graph-portal-memcheck.log`.

No production activation, push or remote CI.

### Native plugin scope registration and retirement phase ownership

The actual selected Native PluginHost now constructs a unique Native
registration owner for each PluginScope before invoking its start
callback. The registration phase is no longer a Python mutable field
in that graph. A typed Portal adapter observes the phase/publication
fact and supplies the exact module-registry ownership guard on each
claim, publishing, commit, withdrawal, retry, abandon or close receipt.
Retirement event selection also belongs to the Native owner. Illegal
operations preserve the phase and return the actual attempted event;
closed scopes avoid a retired roster lookup. Plugin registration
ABI 1 is required at Native bootstrap, without per-operation fallback.
The portable reducer remains an independent reference.

Jacquard supplies the new PluginRegistrationPhase relation.
The exception-disabled driver exhaustively enters every phase and
exercises 112 state/ownership/event combinations. Its 16 legal
guarded edges exactly match the independently generated core
registration reducer used by the existing ownership proof. The
actual checker verifies native generated relation conformance,
structural TLC, then the existing exact business relation under
TLC: two positive checks, two expected safety counterexamples and
one retry/replacement witness. It does not claim the structural
model proves arbitrary Python callback effects. Log:
`build/native-resident-cutover-direct/plugin-registration-tlc.log`.

The rich Portal extension rebuilt. Its exhaustive 126 transition/
retirement cases preserve phase, publication and refusal diagnostics;
invalid converter values and ABI refusal are covered. Actual selected
Bootstrap, real synthetic plugin scope lifecycle, and the existing
registration ownership fixtures now exercise both portable and
Native implementations, including old private cleanup retry after a
replacement owns the module name, failed publication and stale owner
isolation. 237 focused pytest regressions passed, one independent
registration CTest passed, and mypy passed 128 files.

Valgrind: the standalone driver has zero allocations and zero errors.
The actual Python/Portal edge exercised 1024 complete registration
lifetimes with zero definite/indirect/possible loss and zero access
errors (628397 reachable bytes, 36 suppressed bytes).
Logs: `build/native-resident-cutover-direct/plugin-registration-memcheck.log`,
`build/native-resident-cutover-full/plugin-registration-portal-memcheck.log`.

The per-scope registration phase is now Native in the mixed graph;
plugin-generation membership, physical lifecycle orchestration and
the full independent plugin/Resident composition remain open.
No production activation, push or remote CI.

### Native authority for plugin generation and rollback membership

The actual selected Native PluginHost now uses one ordered Native roster
for both retained generations and pre-generation rollback debts. A plugin
name cannot simultaneously belong to both. Native allocates exact
non-reused membership tickets and generation numbers, with rollback debt
not consuming a generation number. The old Python generation counter is
unused in the Native graph. Python keeps only opaque instance/scope/handle
or rollback record bindings under detached tokens, and presents two
read-only borrowed mapping views. Their weak owner reference avoids a
new reference cycle. Short interpreter-edge serialization joins the
typed receipt with its payload binding; no callback or cleanup runs
under that lock and there is no Native mutex/shared ownership.

A release requires the exact kind and ticket and a joined cleanup guard
(the actual scoped registration owner must be Closed when present, and
the existing host invokes release only after successful cleanup). A stale
ticket cannot remove a replacement. Receipt conversion loss reconciles
only the exact candidate payload token or the proven absence of the old
ticket. Recovered receipts are explicitly logged; an unproven observation
retains the opaque binding and refuses further membership operations.
No callback is retried by this adapter. Native membership ABI 1 is
required at bootstrap; the portable dictionary owner remains independent.

Jacquard supplies the PluginMembershipPhase relation. Actual relation
conformance and TLC passed two positive models and seven expected
mutant counterexamples (occupied claim, ticket reuse, generation reuse,
rollback number allocation, foreign ticket/kind, early cleanup release).
These are membership guards, not a proof of arbitrary extension
callback results. Log:
`build/native-resident-cutover-direct/plugin-membership-tlc.log`.

The exception-disabled native driver and rich Portal extension rebuilt.
The driver covers ordered independent names, mutually exclusive debt/
generation, exact release, cleanup refusal, and fresh generation
allocation after replacement. The actual Portal tests cover accepted/
refused receipts, lost claim/release observation, unconfirmed binding
retention, weak-view owner retirement, malformed input and ABI refusal.
Actual selected Bootstrap observes the same Native generation roster.
The first-/third-party staged publication/rollback tests now run against
both portable and Native owners, including early rollback debt,
cancelled publication and retry. The in-memory test repository's disabled
status now matches both actual storage implementations. 284 focused
pytest regressions passed; a final 134-case rerun followed the borrowed
view change. Native membership CTest and contract mypy (128 files plus
direct adapter files) passed.

Valgrind: native driver frees every allocation with zero errors. The
actual Portal adapter exercised 32 owner lifetimes and 1024 generation
claims/releases with empty bindings and immediate borrowed-view
retirement, zero definite/indirect/possible loss and zero access errors
(628397 reachable bytes, 36 suppressed bytes). Logs:
`build/native-resident-cutover-direct/plugin-membership-memcheck.log`,
`build/native-resident-cutover-full/plugin-membership-portal-final-memcheck.log`.

The full independent plugin/Resident composition, extension callback
orchestration and remaining transitional Owner construction sites
remain open; no production activation, push or remote CI.

### Native exact-generation cleanup phase and immutable terminal evidence

The actual selected Native PluginHost now gives every bound generation
its own Native cleanup Owner. The former Python cleanup_started and
cleanup_errors fields become read-only projections of that owner.
Logical unload commitment and retained rollback/cleanup failure are
typed state operations, preserving the latest explicit diagnostic.
The actual Host still withdraws the entry and joins the existing
extension callbacks at the same boundaries. A proven exact membership
release seals the old generation's cleanup value into an immutable
terminal phase. Successful pre-commit rollback remains distinguishable
from irreversible logical unload. A captured package-removal checkpoint
can still observe the retired generation without a live roster slot,
and cannot mutate or observe a replacement through that old object.
Native cleanup ABI 1 is required at bootstrap, without per-operation
fallback. Known missing pure-state receipts reconcile by observation,
not by replaying a physical cleanup callback.

Jacquard supplies PluginCleanupPhase. Actual generated relation and
TLC passed two positive checks and six expected mutant counterexamples:
early release without the external membership proof, lost failure
evidence, evidence erased on begin or release, terminal mutation,
and failure without retirement. The bounded model verifies the phase
and evidence guards, not arbitrary callback effects. Log:
`build/native-resident-cutover-direct/plugin-cleanup-tlc.log`.

The independent exception-disabled driver and rich Portal extension
rebuilt. Actual Native/portable cleanup state comparison includes
successful pre-commit rollback, irreversible cleanup, multiple errors,
retry, invalid diagnostics, terminal mutation refusal and lost
receipt observation. The actual native membership test retains old
terminal evidence across replacement. Entry-withdrawal/package tests
now run with both portable and Native plugin owners and exercise the
real removal checkpoint after cleanup failure and successful retry.
Selected Bootstrap observes the per-generation Native owner.
305 focused pytest regressions passed, the native cleanup CTest
passed, and contract mypy (128 files plus direct adapter files) passed.

The standalone driver frees every allocation; the actual Portal
adapter exercised 32 membership owner lifetimes and 1024 generations
with repeated cleanup failure evidence and final release. Zero
definite/indirect/possible loss and zero access errors were reported.
Logs: `build/native-resident-cutover-direct/plugin-cleanup-memcheck.log`,
`build/native-resident-cutover-full/plugin-cleanup-portal-memcheck.log`.
No production activation, push or remote CI. General plugin callback
orchestration and complete independent Resident composition are not
claimed complete.

### Native exact plugin dependency attachment continuation

The selected live PluginHost now requires plugin-attach ABI 1. One
Native owner holds every active attach attempt, non-reused ticket and
correlation, ordered dependency/restoration positions, exact awaited
observation or callback, and aggregate terminal result. Native makes
the cycle, missing/disabled dependency, blocked, self-attachment and
restoration decisions. The Python adapter performs only the indicated
existing facts, extension callbacks and persistence effects and settles
their typed receipts. The old Python recursion set remains empty in
this selected path. An unconfirmed receipt does not replay an extension
callback; it reconciles only the exact correlation or next sequence.
An exceptional effect unwinds the exact attempt, preserving the
primary failure. No new execution capability or provider access.

Jacquard supplies PluginAttachPhase. Generated-relation conformance
and actual TLC passed two positive checks and six expected mutant
counterexamples for stale sequence, dependency/blocker order, successful
self attach, suspension clearance and early close. This bounded model
covers one dependency and one restoration, not arbitrary extension
effects. The independent driver also exercises multiple dependencies
and restorations, nested attempts, cycles, malformed/wrong receipts,
exact abort and non-reused tickets.
Log: `build/native-resident-cutover-direct/plugin-attach-tlc.log`.

The selected Bootstrap and real local plugin lifecycle tests observe
the same live owner; portable/native failure comparisons preserve exact
cycle and missing/disabled dependency diagnostics. Lost or malformed
admission, continuation and close receipts have real Portal tests.
309 focused regressions passed; after correcting the four plugin
phase lookups to read the already-generated constexpr edge table
rather than the non-constexpr accessor, the actual GCC extension
rebuilt and 179 related regressions passed again. All four exception-
disabled native plugin CTests passed, and the corresponding standalone
Clang C++20 builds and drivers passed. Fifteen architecture/port tests
and contract mypy (128 files plus direct adapters) passed. The lookup
correction does not alter generated relations.

Valgrind: the independent attach driver freed every allocation,
with zero access errors. The final actual Portal extension adapter
exercised 32 owners and 1024 exact attach/restoration attempts, zero
definite/indirect/possible loss and zero access errors (566561 reachable
bytes, 36 suppressed bytes). Logs:
`build/native-resident-cutover-direct/plugin-attach-memcheck.log`,
`build/native-resident-cutover-full/plugin-attach-portal-memcheck.log`.

The independent production graph still needs full extension composition
and retirement of the old Python Owner construction/effect sites.
This change is the actual selected attachment path, not a declaration
that the remaining Python physical lifecycle orchestration is gone.
No production activation, push or remote CI.

### Separate configured channel admission from recovery configuration

The actual standalone common Resident can now start and restart from a
persisted channel declaration without invoking the recovery wizard. The
new configured socket entry selects the exact enabled/non-detached
socket identity and canonical binding in a read-only transaction under
the already-retained runtime-root lease, before opening the dialogue
owners. It consumes the existing validated generic endpoint inventory,
reads only its own binding, and refuses missing, invalid, ambiguous,
incompatible or unsupported active declarations rather than mounting
only a subset or silently creating/updating a socket declaration.
Disabled and detached other provider rows remain untouched. The socket
hub and actual ingress reply route use the selected persisted endpoint ID.

The original recovery configuration still exists only on the explicit
recovery candidate path, with its existing write transaction and
diagnostics. A common detached declaration type now joins both startup
paths to the same physical adapter and Resident loop. No phase/topology
change, new provider access, or new execution surface is introduced.

The actual independent CLI and native bootstrap/dialogue drivers rebuilt.
17 focused dialogue/socket regressions passed, including the configured
mode's five cold refusal cases, actual two-client dialogue, interruption,
model/think control, joined checkpoint/exit and restart. INSERT, UPDATE
and DELETE triggers on the channel table reject attempted writes across
the accepted configured lifetime and its restore; both successful
lifetimes preserve every declared row. No Python environment is
available to the tested executable. All 11 existing recovery cases
passed with the pinned independent legacy checkout 27874658, including
the three accepted repository comparisons. Both independent bootstrap
library cases and four native hub/restore CTests passed.

Actual Valgrind on the configured common Resident and its restored
successor passed: zero definite, indirect or possible loss and zero
access errors, no suppressions. Logs:
`build/native-resident-cutover-direct/configured-channel-related.log`,
`configured-channel-recovery-oracle.log`, `configured-channel-library.log`,
`configured-channel-memcheck.log` in the same build directory.

This advances cold production composition by removing the implicit
recovery write from the native configured-local channel path. The
complete independent extension/provider graph and production run
admission remain open; no production activation, push or remote CI.

### Actual Native PluginHost startup, cascading detach and shutdown batches

The same selected Native PluginHost now binds a required lifecycle batch
ABI 1. The C++ owner computes its ordered plan directly from the native
dependency graph and retained membership facts, owns the active exact
ticket, next probe/callback/suspension effect, final status and failure
identity. It drives ordinary startup's enabled probes and attempts,
preserving progress after a per-plugin refusal and the prior
deterministic cycle fallback. Cascading detach suspends and joins
dependents in reverse dependency order before the root. Shutdown joins
the retained graph in reverse order and requires a separate final
empty-roster observation. A failed cleanup stops the whole batch,
retaining the dependency owner and reporting the exact blocker. Python
performs only requested existing callbacks, persistence and detached
facts, retaining its portable implementation solely for its separate
route. No new capability, command surface or permission.

The common `ExactContinuation` adapter now supplies the previously
tested receipt recovery for both attach and batch: observe exact
correlation/ticket/sequence after a missing conversion receipt, never
execute the callback twice, and preserve primary failure on close.
The native owners have distinct typed actions and phase relations.
Jacquard generates PluginBatchPhase; actual relation conformance and
TLC passed two positives and eight expected mutants covering missing
receipt identity, enabled probe, dependency order, suspension,
verification, false success, continued failure and early close. The
bounded proof has two ordered members; the independent driver also
checks three-member order, cycle and empty batch cases.
Log: `build/native-resident-cutover-direct/plugin-batch-tlc.log`.

181 first focused regressions passed. The exact final GCC rich Portal
extension rebuilt and 312 final focused regressions passed. The
selected Bootstrap observes the real batch owner; local actual
portable/native Host comparison covers startup after a missing
dependency, cascading detach with cleanup refusal, retained root,
shutdown refusal, and successful retry in the same order. The native
exception-disabled CTest and Clang C++20 driver passed. Fifteen
architecture/port tests and contract mypy (128 files plus four direct
adapters) passed.

Valgrind: independent native driver freed every allocation without
access errors; the actual Portal adapter ran 32 owners, 1024 detach
batches and 1024 shutdown batches with no definite/indirect/possible
loss or access errors (566561 reachable bytes, 36 suppressed bytes).
Logs: `build/native-resident-cutover-direct/plugin-batch-memcheck.log`,
`build/native-resident-cutover-full/plugin-batch-portal-memcheck.log`.

The general physical extension attach/retirement callbacks and the
independent complete bootstrap composition are not yet retired from
the transitional Host. No production activation, push or remote CI.

### Configured native local channel group on one Resident loop

The independent configured-channel startup now mounts every admitted
local socket declaration in its read-only snapshot, rather than
requiring one fixed pal.sock. Each exact binding is a unique leaf in
the private canonical root, with an explicit bound of 64 listeners;
unsupported active provider declarations and invalid/excess bindings
refuse. No automatic configuration rewrite or fallback is introduced.

The actual LocalHumanSocket adapter now owns one exclusive HubDirectory
Lease and stable listener slots, each with its original exact HubPin and
physical transport. Existing generated per-hub lifecycle and the
outer Resident phase are retained. All hub mounts must succeed before
the outer serving state. A failed partial startup joins every attempted
physical listener; unresolved logical debt is not erased. One group
normal admission and round-robin scan preserve the common owner loop.
Each slot has a disjoint peer scope namespace with a non-wrapping
counter, while the external request IDs and local request counters
can coincide. Normal, immediate and side delivery select only the
exact slot and its exact physical reply reservation. The human route
file records the actual endpoint ID, not a default endpoint. The
model receives no channel binding or routing metadata.

The existing generated LocalResidentTextPhase and individual
ChannelHub relations were checked. The new bounded two-slot group
refinement passed two positive checks and seven expected mutants
for partial mount, same-peer immediate admission, wrong route,
premature group join, concealed debt, pending-route close and scope
collision. The existing channel check also passed five positives and
12 expected mutants. No new hand-written transition graph is used.
Logs: `build/native-resident-cutover-direct/local-socket-group-tlc.log`,
`multi-channel-existing-tlc.log`.

The actual standalone binary and drivers rebuilt. 18 focused
socket/dialogue regressions passed, now including two configured
physical sockets with repeated external IDs, cross-hub normal/side
turns, cancellation, status, model/think, checkpoint and restart.
Both configured fixtures verify that partial second bind failure
joins the first listener and preserves the existing non-socket
file and every persisted endpoint row. The native Hub driver
checks exact disjoint routes and group retirement independently.
13 recovery/library regressions passed with pinned legacy 27874658,
including repository comparisons; four CTests passed.

Valgrind: independent hub driver and four actual configured Resident
lifetimes (including restored successor and concurrent side work)
reported zero definite/indirect/possible loss and zero access errors,
no suppressions. The native hub driver retains 200 reachable bytes.
Logs: `build/native-resident-cutover-direct/multi-channel-hubs-memcheck.log`,
`multi-channel-memcheck.log`. The complete independent provider and
extension graph remains open, including owner composition admission.
No production activation, push or remote CI.

### Actual Native plugin attach/reload/enable/disable management transactions

The selected live Host binds required management ABI 1, alongside the
Native attach and lifecycle batch owners. The C++ authority now
decides removal and missing/disabled admission, generation-preserving
attach, cleanup-before-reload, enable projection/rollback/commit and
disable-after-cleanup. It retains the exact operation ticket, original
enable facts and continuation. The Python adapter supplies only the
observed facts and existing extension/storage effects. It preserves
the exact refused detach result and declared presentation shape.
Failed or exceptional attachment restores the explicit old
preference through the Native continuation, preserving the primary
error. A missing unresolved preference-write receipt cannot be closed
as a successful abort; the exact attempt is retained and subsequent
management admission/clean Host shutdown refuse. No new capability,
execution surface or permission is introduced.

Jacquard generates PluginManagementPhase. The generated relation
and actual TLC passed two positives and seven expected mutants
covering stale receipt, cleanup order, missing staging/restoration,
commit before attach success and unconfirmed abort. The bounded
management refinement is for one operation/record, not a verification
of arbitrary extension callbacks; the native driver additionally
exercises the explicit post-rollback generation probe, disabled and
removal outcomes, third-party restoration refusal and exact closure.
Log: `build/native-resident-cutover-direct/plugin-management-tlc.log`.

184 focused checks passed initially; 314 final plugin, publication,
withdrawal, persistence and selected Bootstrap regressions passed
against the actual rebuilt rich Portal extension. Native/portable
actual local Host comparison includes initially disabled dependency,
ordinary attachment failure, thrown attachment and preference
restoration, successful enable, preserved attach, reload, cascaded
disable and subsequent restoration. Exact lost write receipt recovery
and unknown admission/closure are covered. The exception-disabled
GCC CTest and Clang C++20 driver passed; 15 boundary tests and contract
mypy (128 files plus three direct adapters) passed.

Valgrind: independent native driver freed every allocation. The
actual Portal adapter exercised 32 owners and 2048 enable rollback /
reload lifetimes, zero definite/indirect/possible loss and zero access
errors (566561 reachable, 36 suppressed bytes). Logs:
`build/native-resident-cutover-direct/plugin-management-memcheck.log`,
`build/native-resident-cutover-full/plugin-management-portal-memcheck.log`.

The physical extension publication/retirement callbacks and full
independent graph composition are still open. No production
activation, push or remote CI.

### Actual exact-generation retirement continuation

The selected live PluginHost now binds Native retirement ABI 1 for
its actual per-generation detach path. One Native attempt captures
the exact generation or pre-generation rollback membership ticket;
the language edge re-observes that exact opaque binding before each
requested effect. The owner chooses reversible background/withdrawal
preflight, resume and attached diagnostic, irreversible logical
cleanup commit, exact cleanup debt and final release. A fresh cleanup
and a retry retain their original distinct diagnostic formatting.
Known callback exceptions preserve the primary error and the existing
failure publication boundary. A missing physical receipt cannot be
closed as a successful abort or be reissued against a newer member;
unknown attempts remain retained and clean Host shutdown refuses.
No new execution capability or permission is introduced.

Jacquard supplies PluginRetirementPhase. Generated relation conformance
and actual TLC passed two positive checks and eight expected mutants
for exact receipts, preflight/withdrawal/commit order, retained
cleanup evidence, release/success after joined cleanup, and
premature closure. The bounded model covers one exact member and
does not prove arbitrary callback effects. The native standalone
driver covers fresh, retry, rollback, vacant and invalid record cases,
duplicate/replaced identities and distinct failure diagnostics.
Log: `build/native-resident-cutover-direct/plugin-retirement-tlc.log`.

186 first focused checks and 316 final focused regressions passed
against the actual rebuilt rich Portal extension. The actual
Native/portable local Host comparison includes reversible withdrawal
refusal, irreversible cleanup failure retaining the original
generation, and successful retry. The selected Bootstrap observes
the native retirement owner. Exact loss recovery, unknown closure
and failed callback evidence have actual Portal tests. Exception-
disabled GCC CTest and Clang C++20 driver, 15 boundary tests and
contract mypy (128 files plus four direct adapters) passed.

Valgrind: independent native driver freed every allocation; the
actual Portal adapter exercised 32 owner lifetimes, 1024 fresh
failed retirement and 1024 retry/release transactions with zero
definite/indirect/possible loss and zero access errors (566561
reachable, 36 suppressed bytes). Logs:
`build/native-resident-cutover-direct/plugin-retirement-memcheck.log`,
`build/native-resident-cutover-full/plugin-retirement-portal-memcheck.log`.

The physical extension scope publication/withdrawal/cleanup callbacks
and full independent Bootstrap graph remain open. No production
activation, push or remote CI.

### Actual Native PluginScope deferred cleanup stack

All selected Native scopes now bind required scope-cleanup ABI 1.
C++ owns the deferred LIFO roster, non-reused callback ticket,
exact attempt sequence, Ready/Invoking/Waiting/Checking/Done phase
and the last exact settlement. Python retains only bound callback
payloads and already returned language futures. A pending future
is joined by observing that same future, never rerunning the
callback while it waits. Failure retains the head and all earlier
dependencies; success releases the exact opaque payload only after
its Native receipt. Reentrant cleanup and registration during an
in-flight head refuse; a missing conversion receipt reconciles
only the exact registered token, claim or settlement. Unknown
receipts retain the binding and refuse further cleanup. Native
scope `cleanups` becomes a borrowed read-only inspection sequence;
the portable declaration and `scope.defer` callback API are preserved.

Jacquard supplies PluginScopeCleanupPhase. Actual generated relation
conformance and TLC passed two positive checks and six expected
mutants for wrong callback/sequence, LIFO, early pop, pending
re-invocation and lost waiting token. The finite model covers two
callbacks and bounded receipt attempts, not arbitrary Python future
semantics. The standalone driver covers registration, exact pending
poll, retry, duplicate/stale claims and clean retirement.
Log: `build/native-resident-cutover-direct/plugin-scope-cleanup-tlc.log`.

190 first focused regressions passed, and 321 final focused cases
passed against the actual rebuilt rich Portal extension. The selected
Bootstrap verifies actual per-scope Native ownership. The portable
and Native scope tests both exercise an already scheduled Future,
failed future followed by retry, same-loop task cancellation and
dependency retention. Actual Portal lost registration/claim/settlement
and unknown receipt tests prove callbacks are not repeated.
Exception-disabled GCC CTest and Clang C++20 driver, 15 boundary
tests and contract mypy (128 files plus two direct adapters) passed.

Valgrind: independent native driver freed every allocation. The
actual Portal adapter ran 32 scope owner lifetimes and 1024 pairs of
LIFO callbacks with actual pending Python futures and repeated polls,
zero definite/indirect/possible loss and zero access errors (628397
reachable, 36 suppressed bytes). Logs:
`build/native-resident-cutover-direct/plugin-scope-cleanup-memcheck.log`,
`build/native-resident-cutover-full/plugin-scope-cleanup-portal-memcheck.log`.

The generic physical registration and rollback orchestration and
complete independent extension/bootstrap graph are still open.
No production activation, push or remote CI.

### Actual Native scope rollback and registration withdrawal continuation

The selected live PluginHost binds required scope rollback ABI 1
for both a failed staged attach and a committed generation cleanup.
The Native owner consumes actual registration-phase receipts and
owns the joined ordering of candidate preparation, registration
retirement, entry revocation, unmount, surface withdrawal, exact
unregister, withdrawal settlement, LIFO cleanup, import cleanup and
final registration close. The language edge executes only the named
existing physical effect on the captured scope and handle. No
callback looks up a successor by name. Scope absence, already
cleaning/closed registration, ordinary withdrawal or cleanup failure
and exceptional propagation retain the existing outcome boundaries.
Missing physical receipts retain the attempt and refuse clean Host
shutdown rather than allowing blind replay. No new capability or
permission is introduced.

Jacquard generates PluginScopeRollbackPhase. Generated-relation
conformance and actual TLC passed two positive checks and nine
expected mutants for exact sequence, ordered revocation/withdrawal,
joined cleanup and import guards, and premature closure. The bounded
model covers one scope's physical effect receipts; it is not proof
of arbitrary callback effects. The native driver also covers absent
scope, failed unmount, failed stack, retry, and invalid registration
phase evidence. Log:
`build/native-resident-cutover-direct/plugin-scope-rollback-tlc.log`.

192 first focused regressions and 322 final focused regressions
passed against the actual rebuilt rich Portal extension. Actual
selected Native/portable plugin publication, cancellation, surface
withdrawal failure, deferred cleanup debt and exact generation retry
tests preserve the existing local behavior. The real selected
Bootstrap observes the same Native scope rollback owner. The
actual Portal exact sequence/lost effect receipt tests pass.
Exception-disabled GCC CTest and Clang C++20 driver, 15 boundary
tests and contract mypy (128 files plus three direct adapters) passed.

Valgrind: independent driver freed every allocation; actual Portal
adapter ran 32 owners, 1024 failed rollback and 1024 exact retry /
close transactions, zero definite/indirect/possible loss and zero
access errors (566561 reachable, 36 suppressed bytes). Logs:
`build/native-resident-cutover-direct/plugin-scope-rollback-memcheck.log`,
`build/native-resident-cutover-full/plugin-scope-rollback-portal-memcheck.log`.

Physical attachment/publication orchestration and complete
independent extension graph remain open. No production activation,
push or remote CI.

### Actual Native staged plugin attachment and publication

The selected Host now requires Native publication ABI 1. Its actual
`_attach_plugin` path no longer uses the portable business sequence.
Native owns the effect progression from factory load, scope creation,
staged start and registration through exact generation claim, publication
callbacks, observer/subscription publication, status and commit. Physical
language callbacks and their existing authorization remain unchanged;
the factory/start/extension callback implementations are shared with the
portable path. Native decides failure rollback, retained cleanup debt,
exact-generation release and final diagnostic publication. Publication
effects after claim verify the same native membership ticket and opaque
generation; cleanup never mutates a replacement generation. Unknown
effect receipts pin the language payloads and refuse clean shutdown
instead of repeating a callback.

The generated Jacquard PluginPublicationPhase is the transition
authority. Relation conformance and actual TLC passed two positive
checks and seven expected mutants for exact receipt, ordered effects,
binding before publication, rollback, cleanup debt/release and terminal
closure. The finite safety model covers a bounded single staged
publication, not arbitrary extension behavior. Native GCC
exception-disabled CTest and Clang C++20 driver passed.

Actual rebuilt rich Portal regression: 323 focused cases passed;
159 targeted cases passed again after adding payload pins. Selected
Native/portable publication and rollback fixtures cover cancellation,
failed generation publication, import cleanup, extension cleanup debt,
and retry; the real selected Bootstrap asserts the new owner. The
actual Portal receipt-recovery test exercises lost claim settlement,
stale continuation, and retained unknown effect. The initial focused
run had one new fixture error (raw Portal expects int, not IntEnum);
the corrected fixture passed. MyPy 128 contract files plus two direct
adapters, 15 import/port checks and formal inventory passed. The separate
dynamic-access gate still fails on the same 28 unrelated transitional
sites, verified against the pre-change Host and baseline; only the
three already-declared plugin loader reflection sites moved.

Memcheck: independent driver freed every allocation; actual Portal
adapter ran 32 owner lifetimes, 1024 failed publication transactions and
1024 clean commits with opaque payload pin/release. Default CPython
allocator produced zero definite/indirect/possible loss and zero access
errors (566561 reachable, 36 suppressed bytes). An additional
PYTHONMALLOC=malloc diagnostic cannot be counted as green: the
import-only Python/Portal baseline already reports loss, and 2 versus
2048 complete transactions yield the same combined definite/possible
loss (480820 bytes), with no transaction-count growth. Logs:
`build/native-resident-cutover-direct/plugin-publication-tlc.log`,
`plugin-publication-memcheck.log` in the same build, and
`build/native-resident-cutover-full/plugin-publication-final-pytest.log`,
`plugin-publication-pins.log`, `plugin-publication-portal-memcheck.log`
and `plugin-publication-pythonmalloc-*.log`.

Generic attached plugin lifecycle decision ownership is now substantially
collected; the independent extension/provider composition and physical
language-host boundary are still open. Source gate still refuses 18
legacy construction/effect sites. No production activation, push or
remote CI. Prioritize the actual independent composition and remaining
legacy Owner paths rather than further splitting individual lifecycle
effects.

### Actual configured socket and passive provider composition

The independent common Resident now mounts a persisted built-in null
discard endpoint alongside the configured socket group on the actual
resident owner loop, without Python plugin composition. The common
PhysicalHubMount owns exact pin/registration/publication/retirement
receipts; each transport only produces physical readiness, drain and
join evidence. Socket and null slots use the same generated HubOwner and
one stable HubDirectory with a single exclusive Lease. The null slot
does not open /dev/null or manufacture an ingress/reply route. Existing
endpoint identity may not be rebound by a failed mount. Configured
startup admits the canonical discard binding, observes its first-party
enable preference through the native config owner in the same read
transaction, and refuses malformed preference/binding facts. A disabled
provider remains unmounted. The ready roster names the exact planned,
successfully published providers, distinguishing passive ones. The
existing explicit recovery mode is unchanged.

Rebuilt actual independent CLI and native local hub driver. First
focused run: seven passed. After moving the narrow enable projection
into the owning plugin config contract, seven final ordinary/dialogue,
configured-null and disabled-provider tests passed, including full
actual multi-peer dialogue/controls/failed bind, startup/restore and
read-only roster triggers. All 11 selected recovery cases passed with
the pinned legacy checkout; five CTests passed. The actual native hub
fixture now mounts three real hub generations and verifies passive
membership, human route fencing, partial startup cleanup and an
existing identity that must not be rebound.

Updated bounded two-socket/one-passive-provider LocalSocketGroupSafety
and actual generated relation conformance: two positive TLC checks and
eight expected mutants, including fabricated passive human ingress.
Rechecked the existing HubPhase/publication/directory/composition
models: five positives and 12 expected mutants. The relation topology
is unchanged; these are bounded logical/receipt checks, not a proof of
arbitrary external provider effects.

Valgrind on the native local hub driver and actual configured-null
resident startup, multi-round dialogue, shutdown and restored
successor: zero definite/indirect/possible loss, zero errors, no
suppressions. Reachable blocks were recorded (driver 200 bytes; restored
process 2667 bytes), not claimed as freed memory. Logs all in
`build/native-resident-cutover-direct/configured-provider-*`.

This advances the independent provider graph, not full Null plugin
default provisioning or proactive delivery. The external provider
language adapter and full independent Bootstrap/extension graph are
still open. No production activation, push or remote CI.

### Actual owning human semantic body reaches Native History and Model

The actual common Native socket resident now moves normalized typed
human body values through the existing FF Resident admission and Open
effect into the native History owner. Transport reply binding and
human command parsing stay outside the semantic body. The contract
cannot represent arbitrary metadata, provider replay, assistant/tool
authority or control commands. Ordinary socket text keeps its original
wire behavior, but no longer uses the inline legacy input member.
The opening Program transfers the body by value into its unique Open
effect; the Dialogue owner moves its parts directly into native user IR.
There is no new shared pointer or message-JSON materialization.
The old registered-body/inline Portal paths retain their exact
existing behavior for the remaining transitional runtime.

Actual ordinary Native generation now consumes ordered text and
normalized inline image values, with bounded UTF-8 and data-URI framing
checks. The bound model Shape retains all real vision and semantic
protocol admission. The actual rich-body fixture uses a vision-enabled
completion assembly, publishes text/image/text, compares all three
wire parts, and verifies the exact reconstructed native user parts
and typed conversation origin after cold restore. Ambiguous sources,
malformed body and unresolved artifact exposure fail explicitly;
an unresolved artifact is refused before L1 or provider submission,
not dropped or treated as successful. There is no new file access.
The socket framing remains unchanged, and the complete external provider
adapter/Artifact Exposure graph is still not admitted.

Actual final independent exception-disabled build: 13 ordinary/resident
effect, configured local provider, model/think/control, compact, side
and restart regressions passed. The first rich fixture correctly failed
because it declared vision in its catalogue but omitted the shape's
actual vision option; fixing the fixture's coherent bound model policy
produced the accepted wire and restore. The actual native noexcept
Resident CTest with semantic guard fixtures passed. Independently
pinned Python 27874658 vs real common Native CLI semantic oracle:
eight passed (effort, model, handoff, all three cross-shape routes,
reset and legacy migration). The rebuilt rich Portal extension passed
34 live/event-owner and 29 registered-opening/interjection regressions.
No full release suite or production gate claimed.

Generated-relation conformance and TLC: HumanBodyOpeningSafety plus
TurnProgramPhase two positives and five expected guard mutants. Existing
turn program/foreground/round-resource harness rechecked seven positives
and 18 expected mutants. Actual DialoguePhase and DialogueSafety also
passed. These are bounded logical body/receipt properties, not a
proof of arbitrary image bytes, extension policy or transport I/O.

Valgrind on the actual rich Resident fixture and configured-null
Resident startup, multiple turns, shutdown and restart: three process
lifetimes, zero definite/indirect/possible loss and zero access errors,
no suppressions. Reachable process allocations (656 and 2667 bytes)
are recorded. Logs in `build/native-resident-cutover-direct/human-body-*`
and `build/native-resident-cutover-full/human-body-*`.

This removes the ordinary common Resident's text-only ingress
representation restriction and advances the unified human body contract.
The external provider transport/language facade, artifact exposure,
full independent Bootstrap composition and remaining legacy Owner paths
are still open. No production activation, push or remote CI.

### Typed external physical adapter on the actual common Resident

The actual common Resident now composes explicitly declared external
human providers through a unique owning type-erased physical transport
and factory. Local sockets use the same transport contract; passive
discard still participates in the same stable native HubDirectory.
External-only startup is possible when an explicit factory supplies the
registered provider; the default independent CLI has no such registration
and refuses unknown active kinds. Cold configured startup is read-only.
The factory lifetime contains every adapter lifetime and no shared
ownership or Python interpreter is added to the independent binary.

Typed human semantic ingress and typed presentation frames replace the
socket-specific representation at the common group boundary. Only
plain text is eligible for native human control classification; normalized
semantic bodies remain ordinary user input. Provider-private route data
stays at the physical transport and is never exposed to the model.
The exact slot namespace and native admission classification are checked
before accepting an ingress. Per-slot bounded accepted-delivery credits
verify exact routes, preview/terminal byte counts and coalescing against
actual delivery receipts. Incorrect or missing receipts cause explicit
failure and unresolved hub membership instead of false cleanup success.

The actual independent Resident's fixture external provider exercises
external-only and socket/null mixed composition, normalized rich human
input, native status/quit, typed presentation, and cold restore. It also
checks startup refusal, cross-slot ingress, wrong delivery receipt and
lost receipt failures. It is a local in-memory adapter, not a language
bridge or a production external provider. The ordinary socket wire
representation remains unchanged.

The final rebuilt exception-disabled executable and native drivers
passed 19 focused dialogue cases, 19 bundle/recovery cases including
six external-provider cases, and five CTests. The independent pinned
legacy semantic oracle passed eight cases before the final factory
ownership and noexcept signature tightening. Generated relation
conformance and actual TLC: LocalSocketGroupSafety and
HumanDeliveryCreditSafety each passed the generated phase and bounded
safety model; ten and four respective expected mutants produced
counterexamples. The logical checks do not certify arbitrary external
adapter effects.

The external language facade, actual independent production extension
graph, complete artifact exposure and remaining legacy core construction
sites are still open. No production activation, push or remote CI.

Final Valgrind validation also passed the native local hub driver and
all six external physical adapter cases (eight independent Resident
process lifetimes). Zero definite, indirect or possible loss, zero
memory-access errors, no suppressions. Reachable allocations remain
reported in the logs, not counted as freed. Build and validation logs
are in `build/native-resident-cutover-direct/external-channel-*`.

### Actual optional Portal physical language queue on the common Resident

The common owner now accepts a reusable queued physical transport with
a uniquely owned typed port. The native slot allocates stable actor
scopes, owns request/receipt tickets and bounded input/output credits,
and watches a nonblocking provider notification pipe using libuv.
Ordinary ingress waits while a physical reply is still reserved.
This fixed an actual asynchronous failure: a ready next message could
formerly be interpreted as a failed listener after the previous control
settled but before its physical delivery. Wrong ticket/extent and
unresolved delivery refuse clean hub retirement. A one-shot five-second
receipt deadline applies only while a physical credit is outstanding;
there is no ingress polling timer or automatic replay.

The optional CPython language adapter binds five exact operations in
`human_queue_import.def`. The exception-enabled Portal conversion
boundary translates errors to typed native refusals, and the actual
transport compiles with exceptions disabled. The Python facade retains
existing `ChannelEnvelope`/response handles and translates only plain
text or normalized rich-text parts. Native-facing calls exchange
bounded queue values; the fixture's physical render happens on its
separate Python provider thread and publishes an actual receipt.
The language queue observes Python with the GIL; an arbitrary provider
must not perform blocking I/O in those calls. There is no alternate
Native/Python Turn or model runtime, and the standalone executable
does not link libpython.

The optional test host explicitly registers the local fixture kind in
the actual independently running Resident. It drives ordinary generation,
human control classification, delayed physical presentation, exact
route persistence and a restored successor. The actual model wire
contains no provider-private metadata or handle. Malformed Portal input,
a wrong receipt, a deliberately lost receipt and physical render failure
are distinguished. A failed physical render records a failed receipt
rather than delivery success; lost/invalid receipts leave unresolved
hub membership. The same actual queued transport also runs against
a pure native local fixture without any interpreter.

Focused validation: five optional language integration cases and seven
external physical provider variants passed on the rebuilt executable;
19 ordinary Native dialogue cases, 19 preceding bundle/recovery cases
and five native CTests passed during the same change. Generated-relation
conformance and actual TLC passed the phase, HumanDeliveryCreditSafety
and QueuedHumanPhysicalSafety models; eight expected guard mutants
produced counterexamples. The bounded model does not certify arbitrary
adapter effects or the provider's own queue/language scheduling.

Unsuppressed Valgrind: the pure native queued fixture passed startup,
ordinary dialogue, controls, shutdown and cold restore (two process
lifetimes, zero definite/indirect/possible loss, zero errors). The
optional embedded Python cases did NOT pass whole-process Memcheck:
240 bytes definitely lost and 1,584 bytes possibly lost in the first
language cases, and 240/1,504 bytes on the final lost-receipt case,
with allocation traces in pydantic_core/CPython. Independent import-only
measurements reproduced 240 bytes definitely lost and 1,616 bytes
possibly lost in the venv interpreter; the identical embedded host
without any Resident or transport reproduced 240/1,776 bytes.
No access errors were reported in the optional provider runs. These
are separate third-party import baseline observations, not a whole
Python-process leak-free claim or a suppression. Logs remain in
`build/native-resident-cutover-direct/python-channel-*`.

This is actual local human ingress/render through the language Portal,
not production activation of arbitrary providers. The legacy endpoint
base and package initialization still import portable contract/service
definitions; the actual production provider loader, language lifecycle,
complete rich-image/artifact projection, extension composition and the
remaining legacy production owner construction sites are still open.
No production activation, push or remote CI.

### Coherent Native declared-provider admission on the actual common host

The real configured Native host now observes external provider claims
through the existing native cold plugin roster instead of treating
presence of a physical factory as sufficient configuration authority.
The plugin preference reader exposes its existing projection inside a
caller-owned read transaction. The same SQLite snapshot selects active
endpoint rows and effective provider preferences under the retained
runtime and package lease; the existing manifest parser retains only
declaration facts and does not supply executable entrypoints. Conflicts
and malformed declarations refuse before startup. Disabled and
pending-removal claims stay unmounted. An enabled claim must match
the exact explicitly registered owner, endpoint type and version, and
the common host refuses unresolved plugin/port requirements rather
than assuming unavailable services. Unknown unregistered endpoints
retain the original unsupported diagnostic.

The optional Portal language factory now consumes explicit module
registrations keyed by provider/version and declared channel types,
with duplicate registry rejection. The selected version enters the
typed open operation; the physical factory is not selected from an
untrusted entrypoint field. Existing injected native fixture adapters
are marked explicitly as such, separate from normal configured startup.
The pure C++ independent executable can mount its ordinary socket with
disabled external declarations present without initializing Python.

Actual integration tests use the optional host with a manifest whose
entrypoint intentionally cannot be imported, yet the explicit exact
registration reaches ordinary Native generation and physical delivery.
Missing/malformed claims, duplicate kinds, different owner/version,
unbound dependencies and malformed preferences are refused before the
adapter is imported. Manifest-default, persisted first-party, installed
third-party, retained preference and pending package removal cases
exercise ordinary socket startup with the external row unmounted.
Installed preference takes precedence over retained preference. A
disabled provider remains unmounted even in the optional host when an
explicit factory exists. Configuration rows and provider preferences
are preserved; the model owner may still commit its own think setting.

Validation: 17 focused declared/language provider cases; 21 existing
native plugin preference/roster cases; 20 common bundle/recovery cases;
19 native dialogue variants (four configured diagnostic cases re-run
after preserving the original unsupported code); five CTests. Generated
relation conformance and TLC passed the existing LocalResidentTextPhase,
LocalSocketGroupSafety and ConfiguredProviderAdmissionSafety models,
with 10 existing and five new expected guard mutant counterexamples.
The formal checks are bounded and do not prove dynamic language code
or arbitrary provider effects.

This removes a cold configuration authority seam, not the remaining
production dynamic provider/plugin host or service dependency graph.
The optional physical language facade still uses bounded queue
callbacks; actual provider-specific loading, lifecycle, rich attachment
projection and independent production Bootstrap remain open. No
production activation, push or remote CI.

Final Valgrind on the actual configured native socket with a disabled
manifest and with an installed disabled third-party preference: two
process lifetimes, zero definite/indirect/possible loss and zero
memory-access errors, no suppressions. Raw reachable allocations
remain recorded. All logs are in
`build/native-resident-cutover-direct/declared-provider-*`.

### Actual reusable language-provider lifecycle and exact opaque mount ticket

The previous Portal test host no longer implements its own provider
thread/lifecycle. The actual reusable `PhysicalProviderRegistry`
and `NativeEndpointAdapter` own only provider-local transport resources.
A process-scoped non-wrapping Native cold ticket identifies each Portal
instance; the language registry binds and fences that exact ticket
(including refused attempts, using a monotonic watermark). Every
language operation, including cleanup, addresses the ticket rather
than an endpoint name. Stale cleanup cannot close a replacement of
the same endpoint. The native generated HubDirectory/PhysicalHubMount
continues to own logical mount, publication and retirement.

The existing normalized `ChannelEndpointQueueBase` can bind its
exclusive physical ingress to this facade. Input refusal is explicit,
including an attempted fallback when the old mailbox is occupied.
There is no new portable business mailbox/turn/control owner. The
provider supplies its normalized body projection and true render
coroutine; its own lane runs startup, actual async presentation,
quiesce and stop. Startup and physical retirement have bounded cold
joins; the native steady-state calls only exchange detached values
and wake the provider lane. No assumed-success render fallback.
The physical facade counts outstanding admitted presentations until
their receipt is taken; a notification failure before consumption
refuses admission, while one after consumption cannot be reported as
not submitted. Cancelled rendering keeps unresolved debt.

Actual independent common Resident integration exercises the reusable
physical facade, not a fixture-owned thread. The local provider traces
verify start/render/quiesce/stop all execute on one physical lane,
distinct from the Native Portal caller. Failed partial startup cleans
up in exact order; quiesce/stop failures retain unresolved hub
membership and do not claim a clean close. Existing wrong/lost receipt,
ordinary control, declared-provider gating and cold restart tests
remain. Direct edge tests cover replacement safety, exact stale
tickets, failure cleanup, cancellation, capacity and notification
race outcomes, and prevention of a portable mailbox fallback.
The previous portable shutdown test fixture omitted its required
channel-loop binding and storage-owner collaborators (unchanged
production shutdown code); the fixture now supplies those explicitly
and continues to assert child-failure retention and shutdown order.

Generated-relation conformance and TLC: six positives (hub phase,
publication phase, publication/directory/local composition safety,
and the new PhysicalProviderTicketSafety), 17 expected mutants,
including stale close, reused ticket, early registration/stop and
failed cleanup incorrectly joined. These bounded logical models do
not verify arbitrary provider I/O or Python runtime implementation.

Unsuppressed Memcheck on the optional language host's earlier final
lifecycle cases (normal, failed startup, failed stop) still reports
240 bytes definite and 1,584 bytes possible loss each, zero indirect
loss and no access errors. Independent embedded import-only baseline
with the reusable provider module reproduced 240/1,696 bytes; the
reported allocation traces remain in CPython/pydantic_core. The
whole Python-process check is NOT clean and is not waived or
suppressed. The independent pure Native path remains distinct.
Logs are in `build/native-resident-cutover-direct/provider-lifecycle-*`.

This is a reusable physical endpoint facade integrated through the
actual optional language host, not installation or activation of
the existing production Telegram/WebSocket or other third-party
providers. Actual independent production composition, provider-specific
attachment/projection and broader extension lifecycle remain open.
No production activation, push or remote CI.

Final focused validation: 29 actual optional host/physical edge cases
and 268 affected portable channel lifecycle/provider cases passed.

### Actual Native executable loads the optional physical language image

The physical language implementation no longer requires the separate
embedded test executable to enter the real common Resident. The actual
`pal-native dialogue-configured-socket` entry accepts an explicit
versioned local physical-adapter registry. The Native owner holds
registration, process-scoped mount ticket allocation and the native
queued transport. The optional fixed-bundle image implements only
the Portal language port and its interpreter; it does not link or
instantiate a duplicate native queue, Resident or domain graph.
The existing injected embedding fixture uses the same port contract.

The registry parser refuses duplicate/unknown schema fields, invalid
module names and arbitrary image paths. The image comes from the
actual model-host executable-relative build/relocated component,
with a regular no-follow file, identity observation around loading,
and the exact versioned C ABI entry checked before its factory is
called. Explicit interpreter/import roots are used without ambient
PYTHONHOME/PYTHONPATH. A registered but disabled provider never
maps the language image or libpython; the actual ready resident
process's mappings prove this, and the executable's ELF dependencies
contain no libpython. The optional image links libpython separately.

The lazy image initializes CPython only on first actual selected
physical port creation, on the same Native owner lane. Exact joined
physical slot receipts precede destroying all physical transport
objects and retiring the language factory. Its successful retirement
requires interpreter finalization and dynamic image close. Failure
or unconfirmed cleanup is retained; no live language image is
unloaded and no clean Native close is reported. Physical hub
membership remains independently observable after object teardown.
This makes language composition and teardown part of the actual
Native Resident's existing owner, not a second entry's cleanup loop.

The actual executable and relocated NativeBootstrap component passed
normal local human generation, native controls, physical language
presentation, cold restore, and the previous malformed ingress,
wrong/lost delivery receipt, render/startup/quiesce/stop failure
scenarios. Missing optional images, images with no entry symbol,
wrong ABI and invalid registry descriptors refuse. Runtime maps
verify a disabled configured provider with an explicit registration
does not map Python or the image. The public `run` admission is
intentionally unchanged until the complete independent graph is
available.

Focused validation: 46 actual image/embedded provider and physical
edge cases; 20 previous common bundle/recovery cases; 19 native
dialogue variants; six CTests including the relocated component test.
Generated relation conformance and TLC passed the existing phase,
group, configured-provider guard and PhysicalLanguageImageSafety
models, with 19 expected guard mutant counterexamples including
eager loading, finalizing live object/cleanup debt and premature
unload. The bounded model does not certify arbitrary language
extensions or OS loader behavior.

Final Valgrind: actual disabled-image/native socket lifetime and two
pure Native queued-provider lifetimes had zero definite, indirect or
possible loss and zero access errors, without suppressions. The
actual loaded language image normal case still exits Memcheck with
240 bytes definite and 1,584 bytes possible loss, zero indirect loss,
no reported access errors, matching the previously independently
reproduced pydantic_core/CPython import allocation baseline. This
is not a clean whole Python-process Memcheck claim. Logs are in
`build/native-resident-cutover-direct/language-image-*`.

The remaining independent production plugin/service composition,
provider-specific attachment/projection, general execution/control
and Bunshin ownership gates are still open. No production activation,
push or remote CI.

### Actual Native human Memory Review opening

The actual common configured-socket Resident now mounts
`/memory_review [batch_id]` in its human control registry. Native
physical route resolution and the existing Review coordinator own
authorization, lookup and resume; the archive is opened existing-only
on the FF worker, and absent storage is not provisioned. The same
coordinator as the previous Native domain driver projects the draft to
human text. No Python business effect handles this operation and no
review source data enters the LLM wire. The native scoped archive
worker retains the root lease until exact receipt even on owner
shutdown; an interrupted delivery reports unsuccessful drain.

Interactive editing/submission, provider reconciliation and full
Memory Review presentation remain open; authorized drafts that need an
unbound provider receipt are refused without a submission or durable
mutation. This does not authorize complete Memory Owner or production
cutover.

Focused validation: five actual native review cases (independent
pinned legacy full-state differential, wrong-owner scope, absent
storage, transactional refusal, unbound receipt and held root lease
during shutdown); affected native dialogue and configuration tests;
five native review/socket/restore CTests. Actual Memcheck for the
normal, authorized-refusal and blocked-storage shutdown lifetimes
reported zero definite/indirect/possible losses and zero access
errors, without suppressions. Logs:
`build/native-resident-cutover-direct/memory-review-*`.

Generated local transport and review relations conform to their
Jacquard definitions. Actual TLC passed 11 positive models and 42
expected mutant counterexamples across the review state, review
storage and local socket group suites, including the new root-lease,
human ingress and durable owner guards. This is a bounded guard model,
not a claim of verified arbitrary filesystem or provider behavior.
The source gate still lists 18 legacy construction/effect sites;
public `run` admission remains unchanged.

### Actual native Memory Review cards and human decisions

Private configured Native socket now consumes the existing
`interaction_result` protocol and publishes the existing
`interactive_open/update/resolve` projection, including exact
revision-hashed button token strings, inputs and item rows. The
Native Control owner retains a bounded recent-card table (64 cards,
512 actions per card) binding each issued token and exact input
contract to the server-allocated physical scope and durable batch.
Tokens do not carry action arguments or model authority. Reopening
replaces the old binding; scope changes, stale tokens, invalid input
sets and forged tokens cannot authorize a review mutation. The existing
Review coordinator independently checks the durable owner and revision.
The serial diagnostic socket does not admit interactions.

Manual view/edit/field/save, accept, reject and submit now invoke the
existing native review operation on the FF archive worker. All-skipped
batches complete without provider effects. For nonempty accepted
batches, final human approval is durably recorded and explicitly
reported as not submitted; the actual L3 review provider port is not
yet bound to this graph. A provider-required authorized draft cannot
be reconciled by fabricating a receipt. External queued physical
adapters are still read-only for this review control, with an explicit
notice that card actions are unsupported. The physical language image
ABI moves to 2 to account for the detached frame variant change; both
the optional queue and language conversion explicitly reject unsupported
interactive presentation. No provider or model execution authority was
added.

The pinned separate legacy process matches the full draft state and
public card projection after each open, edit view, field choice, save,
accept/reject and final decision. The differential fixture also
includes reopening on another physical peer, a stale durable revision
while the card remains bound, wrong-scope and malformed selections,
completed cards, and an ordinary generation after the controls.
Source-label display is recovered from the exact opaque source member,
not by admitting arbitrary source metadata into the decision domain.

Focused validation: seven actual native review cases, twenty affected
dialogue cases, 37 optional physical language cases and six CTests
passed. Generated local lifecycle conformance and actual TLC passed
six models and 28 expected guard mutant counterexamples including
the new exact scope, token, input, durable revision and card retirement
guards. The TLA+ model is bounded; actual routing and persistence were
verified by the private runtime fixtures. Both original complete
manual decision scenarios were clean under unsuppressed Valgrind.
Logs: `build/native-resident-cutover-direct/memory-review-card-*`.
This is a Native human control and draft authority, **not** the
complete L3 provider service or production cutover. The final source
gate still lists 18 legacy construction/effect sites.

Final rebuilt binary: seven review fixtures passed again, twenty
selected physical-image fixtures passed, and both extended manual
decision scenarios (including peer replacement and stale durable
revision) passed unsuppressed Memcheck with zero definite, indirect
or possible loss and zero access errors.

### Optional physical language providers carry actual native human cards

The same Native Control review authority now serves opt-in physical
channel adapters through the existing Portal queue. Capability is
declared by the exact physical provider registration and returned with
its wake FD in a typed open receipt. Existing integer-FD modules still
mean noninteractive. ABI 3 coherently rebuilds the native transport and
optional physical language image. A noninteractive provider receives
read-only review text with an explicit notice rather than an unsupported
card or fabricated render receipt.

The provider-owned lane renders a detached, presentation-only
interaction frame and returns the actual delivery receipt. It may
normalize an authenticated interaction envelope into a card ID,
button token and optional input value. No business arguments or action
dispatch are delegated to Python. The queue refuses a selection in an
ordinary user envelope, a normal body in an interaction envelope or a
selection from an undeclared capability. Native independently checks
the physical descriptor, exact actor scope, compiled card binding,
input contract, durable owner and revision before applying the existing
Review operation. Model ingress remains separate.

Actual Native executable with optional language image and the existing
provider-local facade rendered a real private interactive card,
rejected the wrong physical actor and separately the wrong durable
conversation owner, accepted a manual reject, rendered the update and
resolved the all-skipped batch. The full durable state and every card
projection matched the independent pinned legacy process. A subsequent
ordinary question reached the model without review/card data. The
noninteractive fixture preserved the prior explicit read-only behavior.
This is a reusable optional provider contract and tested effect path,
not installation or activation of the production Telegram provider.

Focused validation: 19 review and portable physical-provider tests,
37 existing optional language-image tests, 20 native dialogue variants
and six CTests passed. Mypy passed 128 contract sources and targeted
physical facade checks (3 files). Generated relation conformance and
actual TLC passed seven positive models and 32 expected guard mutant
counterexamples, including the new capability and exact event class
guards. Both complete pure Native manual-review lifetimes passed
unsuppressed Memcheck with zero definite, indirect or possible loss
and zero access errors. The actual Python physical card fixture did not
pass whole-process Memcheck: 240 bytes definite, 1,664 possible, zero
indirect, with allocation traces in pydantic_core/CPython/rpds and no
reported invalid memory accesses. An independent import-only process
of the same fixture reproduced 240 definite/1,696 possible bytes.
No suppression or waiver was added; the remaining third-party
whole-process result is not certified clean. Logs:
`build/native-resident-cutover-direct/external-review-*`.

The L3 provider submission binding and formal production
composition remain open. No production activation or remote CI.

### Actual L3 review submission, receipt recovery and common language ownership

The independent Native configured Resident can now bind the existing
production SQLite L3 plugin's review operations through an explicit
schema-2 language registry. It observes the exact committed provider/
generation under the Native runtime root lease, and takes the detached
nine-value embedding configuration from the actual immutable
HumanDialogueHost startup owner. The plugin does not reread the
portable RuntimeConfig; a changed config file after startup cannot
silently change this bound generation's embedding identity.

The optional language image is now a common Resident-owned resource,
not owned by a Channel mount group. Registered physical channel
construction holds a same-lane exclusive Lease to that stable host.
The review factory creates an owning, scoped effect object, transferred
into the existing FF storage worker; no Python object, repository or
escaping borrow crosses the worker boundary. The host retires the
interpreter/image only after both the physical channel cleanup and
the exact in-flight review receipt have joined. ABI 4 prevents
incompatible image loading. Schema-1 channel-only configurations keep
their previous lazy behavior and do not initialize Python for an
unselected provider.

The provider facade invokes the existing SQLite provider's atomically
committed batch operation and durable receipt lookup; it does not
construct a Python MemoryService. The provider's projection dependency
is now an explicit narrow protocol. This review-only instance has no
L2 owner and refuses unrelated recall/removal projection operations.
Receipt lookup uses an existing read-only repository; the facade
does not provision missing committed storage, does not silently
rebind a changed generation, and retains the provider's forgotten
source guard. An unbound original producer verifier refuses
source-dependent proposals. Native Review remains the sole human
approval and settlement authority.

The real Native human submit/retry path durably authorizes the exact
draft, invokes the existing coordinator's commit operation, and
settles the matching provider receipt. Provider refusal and
unconfirmed settlement are reported distinctly. A deliberately failed
Review catalogue update after a real provider commit leaves one
durable L3 receipt; reopening reconciles it without another mutation.
The actual SQLite fact, FTS, pending embedding, mutation identity and
batch digest match the independent pinned legacy provider process.
No LLM sees private proposal source or card actions. Both socket-only
and combined physical-language/SQLite-provider configurations
completed the real manual review. A shutdown while the provider
worker was held retained the runtime lease until exact receipt
and correctly reported unresolved presentation, not a successful
drain. Missing storage, changed binding, forgotten source, unavailable
source validation and frozen embedding configuration are exercised
by the real runtime fixtures.

Final focused build and validation: 28 actual Review and physical
provider cases, 40 selected dialogue/physical language cases, and six
CTests passed. All 37 physical image cases passed after the common
language lifetime integration before the final native config DTO
refinement. Portable Python review/memory/provider regressions:
130 passed, 34 skipped (the direct standalone build has no opt-in
Python live bridge; an initial invocation lacked the shared fixture,
corrected by explicitly loading the fixture plugin). Contract mypy
passed 128 files, and the new provider facade passes targeted mypy;
a separate broad direct check of the existing SQLite plugin reports
its untyped/decorator/type diagnostics, not certified clean.
Generated-relation conformance and actual TLC: 14 positive models,
58 expected counterexamples across the local composition, review
state and review-store checkers, including provider approval,
generation/source binding, receipt recovery and both-sided image
retirement guards.

The final pure Native manual control lifetimes passed unsuppressed
Memcheck (zero definite, indirect or possible loss, zero access
errors). The real optional Python SQLite provider test did not pass
whole-process Memcheck: 240 bytes definite, 1,584 possible, zero
indirect, with known Python extension allocation traces and no
reported invalid access. Independent import-only of the same
provider facade reproduced 240 definite/1,696 possible bytes.
No suppression or whole-process leak-free claim. Logs:
`build/native-resident-cutover-direct/review-provider-*`.

This closes the actual explicit human L3 review submission path for
the selected SQLite generation, not the entire Memory service.
Compact candidate publication, recall, broader plugin/producer
composition and the legacy production entry remain open. The
public run gate still lists 18 legacy construction/effect sites.
No production activation or remote CI.

### Actual semantic Compact publishes separate human memory proposals

The common Native human Resident now enables the existing optional
Pal continuity memory-candidate schema for explicit, automatic-budget
and portable-handoff semantic Compact. Candidate normalization uses
the existing native validator (including optional malformed-item
diagnostics and candidate count limit). The candidate identity binds
the full validated document; proposal-free identity is unchanged.
The installed summary's rendered text and structured owner summary
exclude both candidate and normalization fields. Provider-opaque
Compact remains distinct and does not fabricate candidates.

After the real Compact history installation, durable checkpoint and
archive-reconciliation receipt, the Dialogue owner releases one
detached proposal with the stable compact-run identity. The actual
human control or active-turn owner resolves its exact physical route.
The FF storage worker observes the committed SQLite provider and
stages the existing Review catalogue transaction, provisioning only
the Review table within an existing archive. No model data selects a
provider or gains submission authority. The resulting card and token
binding are the existing Native Review presentation; nothing is
submitted to L3 before a separate human final decision.

Automatic Compact completion does not release the subsequent model
preflight until the first exact staging receipt. On a failure, the
already committed Compact is not rolled back; the failed original
draft remains in the live turn and is retried once using identical
identity before its final reply or failed/interrupted closure.
Staging refusals and retries are counted in the owner close audit.
A publication failure produces a human warning without replacing the
Compact or model outcome with a fabricated failure/success. One
terminal physical batch carries the detached cards and the existing
terminal; a successfully staged draft remains accessible after cold
restart. Unsuccessful staging before a crash remains a live-turn
retention limitation, not a claimed durable cross-restart outbox.

Actual private runtime fixtures compare the complete staged state
and card against pinned independent Python legacy normalization and
stage behavior. They cover manual Compact, cold restore, automatic
Compact with durable draft observed before the next real model
request, a deliberately refused first stage followed by exact retry
at final reply, retry after resumed model refusal, portable model
handoff, malformed optional candidates, invalid Compact and
persistent stage refusal. The real L3 repository contains no new
facts, mutations or provider receipts from candidate publication.
Candidate title/body/source do not enter subsequent ordinary model
requests, including after cold restore.

The focused generated DialoguePhase conformance and proposal/auto
Compact TLC suites passed five positive models and sixteen expected
mutant counterexamples (including early stage, wrong human route,
premature continuation, lost failed draft, wrong retry identity and
semantic contamination). The full production composition and other
Memory service operations remain open. Public run admission remains
unchanged; no production activation or remote CI.

Final focused validation: 26 actual Compact-proposal/Review cases,
11 existing automatic Compact cases, 16 related dialogue variants
and 14 rebuilt native CTests passed. Actual Memcheck on manual/cold
restore, automatic stage, retry, handoff and final failed-generation
retry lifetimes reported zero definite, indirect or possible loss
and zero access errors, without suppressions. Logs:
`build/native-resident-cutover-direct/compact-proposal-*`.
The source gate still reports 18 legacy construction/effect sites.

### Recall query and result ownership through the selected Memory facade

The existing `recall_memory` capability now delegates to a cold-bound
Recall policy. Default Native configuration requires ABI version 1 and
uses the exact admitted native owner; the independent portable profile
retains the old implementation. There is no per-query fallback.
The declared tool name, schema and execution semantics are unchanged.

The native value contract owns provider selection/defaults, exact
reference and task-scope normalization, view selection, full hit
projection, and model-facing partial-recall diagnostics. One typed
Portal callable transfers the query to the exact physical provider.
The facade checks its provider binding before performing retrieval,
detaches the physical result, and refuses malformed/mismatched
receipts rather than invoking another provider. The provider owns its
FTS/vector/index/usage operations and existing recall ledger effects.
No new state machine, worker or background task is introduced; the
synchronous facet runs on the existing tool invocation lane.

Opaque metadata remains in structured output, including arbitrary-width
integers, without entering the displayed diagnostic or deciding query
admission. The complete selected text (including whitespace and long
records) reaches the existing output snapshot service unchanged.
The old projection is not invoked by the selected Native profile.

Focused validation on the rebuilt full Portal extension: 84 cases
passed, including independent pinned legacy checkout comparison, actual
SQLite provider exact and semantic queries (one retrieval per call),
provider binding and receipt rejection, tool output snapshot paging,
existing memory review/artifact cases and the actual transitional
bootstrap binding. A separately rebuilt no-exceptions native CTest
passed; unsuppressed direct driver Memcheck reported no outstanding
heap allocations and zero errors. Contract mypy passed 128 files and the
two new facade files. Architecture checks: 22 passed, one existing
dynamic-access inventory failure in unchanged channel/execution/LLM/core
files; not claimed clean.

This closes the query/presentation part of Recall in the current
selected hybrid composition, with a native contract reusable in the
independent Resident. The independent general tool continuation and
physical Memory provider routing still need actual Resident integration.
No change to public run admission: 18 legacy production construction/
effect sites remain. No production activation or remote CI.

### Actual independent Resident handles explicit human index refresh

The existing `memory refresh-indexes` command now has a native CLI route
and actual local configuration owner. It does not add a model tool or
slash command. The typed request carries exact optional provider identity,
1–10000 limit (default 32) and a boolean retry-failed policy. The passive
storage-only graph and old synchronous private graph refuse the
operation. In the common independent Resident, explicit schema-2
`review_provider.index_refresh=true` admits a cold-bound Portal facet
in the physical language image (ABI 5). An absent/false declaration
remains review-only; a missing declared facet refuses cold startup.

The configuration Owner holds the route while the existing FF L3
storage lane performs one owning physical operation. The current
independent graph admits refresh at idle only (concurrent refresh during
a legacy active turn is not claimed equivalent). It does not overlap
an active review operation; no new turn is admitted until the receipt.
The provider checks the exact captured committed generation, opens only
existing storage and uses its frozen embedding configuration. The
physical provider owns bounded SQLite/vector effects. No Python
MemoryService, L2, or general model/tool execution is constructed.
The worker retires the image-owned operation object before releasing the
receipt. Resident shutdown retains the root/image across an outstanding
configuration or review effect, including a lost human reply route.

Completed provider receipts (including partial/index errors), refusal
before application, and unconfirmed results are distinct. A malformed
completed receipt does not imply success. The native CLI preserves
legacy status/exit behavior for the completed bounded result and never
automatically retries. The provider-specific inventory remains a
storage-only observation, not a claim of a fully mounted general L3
plugin.

Final focused validation: 28 cases passed (eight actual private
Resident modes plus CLI selection tests). Independent pinned Python
legacy provider refreshes and native end-to-end CLI runs agree on
result and committed index rows with a controlled local embedding
fixture. The cases include bounded success, backend failure, explicit
failed-item retry, malformed receipt, review-only admission, stale
generation refusal, missing declared facet at cold startup and shutdown
while the actual refresh is in flight. The root lease remains held
until the physical settlement. Relevant dialogue/configuration
selection passed 47 cases during the final receipt refinements (47
other dialogue variants deselected); actual Review and native physical
image regression passed 47 cases on the final executable (eight
embedded-driver variants deselected). The older synchronous dialogue
control roster test was corrected to reflect its actual unmounted Review
route. The rebuilt configuration directory CTest and contract mypy
(128 files) passed.

Generated LocalResidentTextPhase relation conformance and actual TLC
passed nine positive models and 45 expected mutant counterexamples,
including the added refresh admission/receipt/join model and six
mutants. The direct native configuration directory driver had zero
outstanding allocations or errors under unsuppressed Memcheck.
Actual optional Python provider process Memcheck completed the physical
refresh but exit code 99: 240 bytes definite, 1,584 possible, zero
indirect, no reported invalid accesses, only standard FDs at exit.
Independent import-only of the same physical facade reproduces 240
definite/1,696 possible bytes. No whole-process leak-free claim.
Logs: `build/native-resident-cutover-direct/index-refresh-*`.

This is actual independent human Memory maintenance, not a general
model tool loop, provider lifecycle or complete MemoryService replacement.
The release source gate remains refused with 18 legacy construction/
effect sites. No production activation or remote CI.

### Actual offline embedding CLI no longer enters the Python Memory owner

The selected Native launcher now forwards the original
`memory embedding migrate/resume` command to the actual independent
executable. The native CLI acquires the same root and legacy package
lease before journal recovery or provider observation. It consumes
the existing Native coordinator, migration journal, storage and
configuration owners, rather than invoking Python migration logic.
The fixed optional physical image (ABI 6) is loaded lazily on the
first real provider request; the launcher only supplies the installed
interpreter spelling and package import root. Pure published-generation
recovery and already-completed resume need no interpreter at all.
Malformed input and held-root refusal do not enter the provider.

Both the transitional binding and independent physical image share the
same typed Portal facet contract/converters. The scoped SQLiteVec
physical facet checks that the exact candidate database and reader
lock exist before opening it. It does not provision a missing candidate
or construct Python MemoryService or L2. A second registration of the
same scope refuses. The native coordinator retains ownership of
journal, candidate reservation, verification, publication and config.
No Python fallback or automatic provider retry is introduced.
The provider scope is closed, its image-owned interfaces are destroyed,
and the interpreter is retired before explicit root lease release.
Unconfirmed physical retirement reports the original durable evidence
and exits the offline process with its OS leases held through exit.
Public journal projection is shared with the existing Native status
owner and does not expose private journal fields.

Final focused verification on the actual standalone artifact:
47 cases passed, including eight actual CLI/physical-scope tests,
existing recovery driver cases and launcher selection. Independent
pinned Python legacy migration and the Native CLI agree on final
public target identity, document/index facts and configuration. Tested
real local fixture embedding failure, resume with wrong pinned model
digest, successful recovery, original generation/pin retention, pure
published recovery with nonexistent interpreter/import root, held-root
refusal, concurrent offline operation refusal during an actual provider
request, malformed patch, missing language binding and missing candidate
refusal. The rebuilt full Portal bridge passed 65 Memory maintenance/
Recall/paging tests. Native physical image regressions: 55 passed,
eight embedded-driver variants deselected. Contract mypy 128 files,
targeted facade mypy and formal inventory passed.

Actual generated embedding journal relation conformance verified
48 observations; TLC passed three positive models and nine expected
counterexamples, including the new offline lease/lazy-provider/
retirement guard abstraction. Actual provider-free native CLI recovery
Memcheck had zero definite, indirect or possible loss and zero reported
errors. The full physical migration committed successfully but its
unsuppressed whole-process Memcheck returned exit 99: 240 bytes
definitely lost (three pydantic-core allocation traces), 1,696 possible,
zero indirect and no reported invalid accesses; only standard FDs
remained. Independent import-only of the exact facade reproduces 240
definite/1,776 possible bytes. No whole-process leak-free claim and no
suppressions added. Logs:
`build/native-resident-cutover-direct/embedding-cli-{memcheck,import-memcheck,tlc-final}*`.

This closes the separate admitted offline Native embedding CLI path,
not the general resident Memory provider/tool execution graph, Bunshin
or public `run` cutover. Source gate remains refused at 18 legacy
construction/effect sites. No production activation or remote CI.

### Selected Bunshin Manager role checkpoint data authentication

The selected Native Manager now cold-binds a versioned
`RoleCheckpointOpener` before catalog/bootstrap work. The actual
repository, its role-session store, and transaction-bound repository
views retain the exact same owner. Existing manager-side stored
checkpoint authentication call sites use this port. The explicitly
portable Manager retains its existing opener. Missing Native ABI
refuses before catalog bootstrap, with no per-operation fallback.

The native authentication owner opens the existing canonical v8
Fernet envelope with the same purpose-separated deployment master
key as the stopped-role-history reader (key derivation shared).
Authentication never creates a key. It checks the exact public
routing header and authenticated identity fields, strictly rejects
ambiguous JSON or malformed canonical fields, and releases plaintext
only on a verified receipt. Opaque private scalar/metadata lexemes
do not enter a bounded binary64 numeric representation. The native
private fragments and the detached plaintext ABI buffer are cleansed
on the corresponding owning scope exits; this is not a claim that
all interpreter/compiler temporary allocations are securely erased.
The language facade performs the existing runtime-snapshot domain
validation. Worker sealing, the separate broker replay authority,
fencing/authorization, continuation publication policy, scheduling,
tool execution, and sandbox permissions are unchanged.

Focused validation on rebuilt direct and full Portal artifacts:
73 checkpoint/selected authentication/lifecycle tests passed (20
dedicated Native authentication cases). The actual selected Manager
bind and transaction-view identity are tested without starting a
role. Authenticated canonical v8 legacy fixtures (including the
independent pinned checkout), opaque large integers, tampering,
mismatched public identity, duplicate keys, missing key, and
malformed private body are covered. The real selected repository's
publication path rejects an unauthenticated checkpoint without
changing its session state or publishing a file. Existing stopped
role-history guard suite passed 16 cases; 22 import/port/Bunshin
ownership checks, targeted mypy, contract mypy (128 files), and the
direct no-exceptions CTest passed.

Unsuppressed standalone Native Memcheck on both valid and refused
authentication had zero definite, indirect or possible loss and
zero access errors (200 bytes still reachable in the success
process). This is a pure authentication operation with no new
state machine or generated relation changes. It is not a claim
that the Bunshin runtime, full checkpoint domain or public run
graph is migrated. Source admission remains refused at 18 legacy
construction/effect sites; no production activation or remote CI.

### Actual physical channel forwards normalized image parts

The optional language image ABI 7 now carries ordered detached text and
inline image values through the existing typed HumanBody Portal
converter to the common Native Resident. The physical adapter retains
its private reply handle. Raw paths, external fetch operations and
channel-local metadata are not part of the input contract. Existing
HumanBody framing and endpoint semantic capability checks remain the
authorities; the converter does not add a second compatibility gate.
Actual Native History and Shape own L1 publication, image replay and
wire encoding. Model preparation refusal now reports its typed catalogue,
policy and budget codes, with the known local image-capability diagnostic
rather than an uninformative outer error code. Provider diagnostics and
raw response data are not exposed by this presentation change.

Rebuilt the standalone executable, optional image, embedded channel
driver and shape SOs. Focused physical channel, provider, Memory Review,
index refresh and embedding CLI regressions: 85 passed. Dedicated actual
image cases: three passed, including an ordered rich body, independent
legacy Completion codec equality, persisted image replay after restart,
malformed URI refusal without submission, and unsupported vision
refusal (extent not submitted). Existing native resident-effects
regression passed; shape SDK corpus: 220 passed. Contract mypy (128
files) and targeted type checking passed. Existing generated
TurnProgramPhase conformance and HumanBodyOpeningSafety TLC passed
(two positive checks and five expected counterexamples). No new
state machine or transfer authority was added.

Unsuppressed physical-image whole-process Memcheck completed the first
resident turn and closed its outbox, but returned 99: 240 bytes
definitely lost, 1,584 possibly lost, zero indirectly lost, no invalid
access reported and only the three standard descriptors open at exit.
The definite allocations trace into pydantic-core. Independently
importing the exact channel fixture reproduces 240 definite and
1,696 possible bytes. The full physical process is not certified
leak-free. No suppressions were introduced. Logs:
`build/native-resident-cutover-direct/rich-image-*memcheck*.log`.
This slice connects already normalized inline images, not automatic
provider attachment ingestion, artifact exposure, arbitrary plugin
mounts or complete public run cutover. The source gate remains refused
at 18 old construction/effect sites. No production activation or remote CI.

### Actual human cache policy settings control

The common Native Resident now routes `/cache_policy` and its two exact
policy arguments through the same human registry, generated Catalogue
continuation, Dialogue Control and Model FF lane used by the existing
local configuration socket. The synchronous diagnostic human session
uses the same command preparation and receipt interpretation. A
malformed argument refuses before a settings transaction. Successful
receipts must bind the requested mode and expected read/write extent;
storage refusals retain their actual extent. The canonical configuration
presentation is shared with the CLI, including committed cache
observation and the explicit `timer_owner: not_mounted` /
`activation: on_start` evidence. This is persisted policy control, not
a claim that the reminder/keep-alive timer or button workflow is mounted.
No changes to cache lifetime, model wire, generation, or tool surface.

Actual common/diagnostic socket and bundle integration passed three
cases, including read, change, malformed refusal, wide-value refusal
and independent pinned legacy configuration-client equality. Reading
the live committed observation after ordinary generation preserves
the anchor epoch and token evidence without another provider request.
44 related Native dialogue and physical channel regressions and 40
cache configuration/policy tests passed. The rebuilt no-exceptions
control/protocol CTests passed, inventory passed, and actual generated
HumanResidentControlPhase conformance plus five positive TLC models
and twenty expected counterexamples passed. No new state topology.

Unsuppressed Memcheck of the actual common Resident socket integration
(including native generation, control, compact, configuration and
shutdown) passed in 22.48 seconds; the resident had zero definite,
indirect or possible loss, zero reported errors, and only the three
standard descriptors remaining. Logs:
`build/native-resident-cutover-direct/cache-policy-memcheck-*.log`.
The independent timer, dynamic extension control composition and
public run graph remain open. Source admission still refuses at 18
legacy construction/effect sites. No deployment or remote CI.

### Physical Channel reply authority is separate from local persistence data

Physical language ABI 8 replaces the provider-private reply-target JSON
in queued ingress and presentation with a nonzero monotone uint64 reply
token. The physical provider retains a detached exact ResponseHandle
and its durable JSON snapshot. It rejects an old token even if the
provider reuses the correlation id, including at the renderer after a
delayed accepted presentation. A stale render refusal cannot remove the
successor route. The Native transport rejects nonmonotone incoming
tokens and binds the exact token to its admitted physical request.
A distinct typed Portal route-snapshot operation reads the private
JSON only for the local route persistence/Review owners, with exact
mount/request/token custody. A missing snapshot refuses with no
generation; no empty route or alternative provider is fabricated.
The existing last-user-route and Review disk schemas and the
model-visible semantic body are unchanged. No new provider startup,
network route, tool or permission is introduced.

Rebuilt the actual independent executable, physical language image,
embedded physical driver and native queued provider fixture. Final
focused regressions: 91 passed (physical language, queue lifecycle,
Review, index refresh, embedding CLI and pure Native queued provider).
The real embedded and independent image cases reject repeated input
tokens and missing scoped snapshots; later valid human inputs still
work following a snapshot refusal. Legacy durable route projection
and absence of provider-private fields from the actual model wire
are tested. The physical provider tests include reused request ids,
delayed stale presentations, old mount and token refusal and ingress
handle mutation after ownership transfer. Contract mypy 128 files,
targeted two-file mypy and formal inventory passed. Actual generated
LocalResidentTextPhase conformance, four positive TLC models and
13 expected mutants passed, including the new bounded route custody
payload abstraction. No new handwritten state-machine topology.

Unsuppressed Memcheck of the pure Native queued common Resident on
both startup and cold restore passed: zero definite, indirect or
possible loss, zero errors, only three standard FDs open. The full
optional CPython physical image completed the first rich-image turn
and joined its outbox, but returned 99 due to 240 definite / 1,664
possible bytes (zero indirect, no invalid access reported); the
definite allocation stacks are pydantic-core. Import-only of the
exact fixture independently reproduces 240 definite / 1,776 possible
bytes. No leak suppressions and no whole-process Python-image leak-free
claim. Logs:
`build/native-resident-cutover-direct/route-token-*memcheck*.log`.
Source admission still refuses at 18 legacy construction/effect sites.
No production activation or remote CI.

### Actual human Memory swap status reads the native durable owner

The independent Native resident now mounts the existing
`memory.swap-status` configuration command and its public CLI syntax.
The request carries an owning typed job identity through the same
directory, exact configuration receipt and FF L3 storage lane.
The shared durable swap-job decoder checks the persisted job/phase/
source/candidate identity; the selected committed generation and
provider are observed in the same read-only catalogue transaction
under the existing scoped root descriptor. The original job JSON is
retained only for detached human status, with duplicate keys and
integer overflow refused rather than rounded. No status observation
initializes storage or changes the job. The result preserves the
legacy status/activation/state contract and error exit code. The
independent composition has no swap runner, so no running job is
fabricated. No launch/resume/cancel or generation publication is
introduced by this read-only route.

Rebuilt the standalone native executable, optional physical image,
common and diagnostic resident drivers, configuration-directory,
inventory lane and native swap store test targets. Actual common and
diagnostic socket cases passed with an independent pinned Python
MemorySwapManager status oracle, including pending/paused and
committed/indexing/error jobs, exact unsigned integers, malformed
and missing job refusal, and an uncommitted SQLite writer. Status
works during a held ordinary model stream without any extra provider
request. Native public CLI cold handoff matches the standalone
refusal when the runtime is stopped. Final focused actual socket
cases 2 passed (the prior actual integration/public-launch run 3
passed); 61 inventory/index-refresh and 37 swap-store/portable
migration related cases passed. Native configuration directory and
no-exception control CTests passed. Generated relation conformance,
seven positive TLC models and 37 expected mutants passed. Formal
inventory and contract mypy (128 files) passed; targeted CLI launcher
and argument contracts passed. Targeted memory CLI mypy still reports
two existing untyped embedding command calls; the broader architecture
check passed 22 cases and failed the existing dynamic-access baseline
for unrelated owner modules. No baseline exceptions were added.

Unsuppressed Memcheck of the actual common Resident configuration,
ordinary generation, compact and shutdown passed: zero definite,
indirect or possible loss, zero access errors, only three standard
FDs at exit. Log:
`build/native-resident-cutover-direct/swap-status-memcheck-*.log`.
No claim of an independent active migration runner or full Memory
cutover. Native source admission remains refused at 18 legacy
construction/effect sites. No production activation or remote CI.

### Native durable Memory swap pause, after exact worker custody

The selected MemorySwapManager retains its existing exact worker join
and exclusion against recovery relaunch. After joining, it transfers
the job identity to the ABI 2 native swap-store pause command on the
owned worker. Native re-reads and changes the actual durable row in one
writer transaction; the Python facade consumes the joined job receipt
instead of independently changing paused/error and saving a materialized
job. It no longer reopens and reloads the job to report cancellation,
and obtains head/provider together. Terminal jobs are a no-write
receipt. Nonterminal Dreaming-owned jobs refuse rather than taking
their foreign ownership. Native changes only the paused/error fields
and row timestamp; the existing JSON lexemes (including wide opaque
integers), phase, generation head and provider identity are retained.
Duplicate keys, missing records, storage faults and unauthorized owner
refusal preserve distinct typed evidence.

The actual independent Native resident also mounts the existing
human `memory swap-cancel` syntax. It admits the inactive local job
while idle (no independent swap runner is mounted), takes the exact
scoped catalogue lease, validates presentation bounds before changing
anything, and uses the same native pause reducer. On success the
joined job and committed head/provider come from the same transaction.
It preserves the legacy paused/error status and program exit code;
commit/rollback/cleanup extent remains explicit on refusal, including
a joined receipt after transport failure. A storage trigger refusal
is not misclassified as a foreign-owner refusal. No generation
publication, automatic migration launch/resume or Sidecar/Dreaming
worker effect is introduced.

Validation: rebuilt standalone executable, image, common/diagnostic
resident drivers, exact configuration-directory and no-exception swap
driver, and the selected full Portal extension (ABI 2). The actual
common and diagnostic socket/private CLI tests exercise pending
pause, terminal no-op, foreign/corrupt/wide refusal, busy control
refusal during generation, unchanged head and exact failure rollback
under a storage trigger. The no-exception durable test checks wide
integer preservation, duplicate keys, terminal unchanged rows and
trigger rollback. Existing native/portable migration tests include
worker join before pause, recovery relaunch exclusion and post-commit
pause/resume. Generated MemorySwapPhase conformance and 2816 finite
transition/guard observations match the portable oracle. Actual
MemoryBackendSwap/MemorySwapRecovery positives, negative cases and
resume witness passed; configuration-directory and local-text
relation TLC passed seven positive models and 37 expected mutants.
Contract mypy (128 files), targeted four files and formal inventory
passed. Full native managed swap runner/restart/resume and public
resident cutover remain open; no production activation or remote CI.

Final focused selected bridge/portable/native store and binding tests:
79 passed, 19 unrelated selections deselected; 61 inventory/refresh
regressions passed. Final actual common/diagnostic cases passed 2,
with the public-launch case already passing the preceding integration
run. Native no-exception configuration/control CTests passed. Actual
final common Resident Memcheck (including cancellation, its refused
storage effect, real ordinary generation, compact and shutdown) and
the direct durable pause driver both passed: zero definite, indirect
or possible loss, zero reported errors; only standard FDs at exit.
Logs: `build/native-resident-cutover-direct/swap-pause-final2-memcheck-*.log`.
Source admission still refuses at 18 old construction/effect sites.

### Native durable launch admission for selected memory migration

The swap-store ABI 3 owns prepare/claim for actual selected manager
launch, explicit resume and recovery admission. It observes job and
committed head in one transaction, ignores terminal and automatically
paused work, supersedes stale work without provider lookup, and refuses
foreign prepublication ownership. Runnable admission gives the manager a
detached exact row/head observation (not a one-use scheduler ticket).
After retaining the exact provider modules, the manager claims against
that same row/head and actual target identity/profile; only explicit
paused admission updates pause/error and timestamp. The original raw
JSON and opaque wide number lexemes are preserved. The portable
implementation remains separate. The manager still owns its single-worker
guard and worker lifecycle; independent swap-resume and the full Native
migration runner remain open.

Validation: actual ABI 3 extension and standalone resident rebuilt.
80 focused selected bridge/portable/native store and binding tests passed
(19 deselected); 9 actual standalone dialogue and memory index refresh
regressions passed. Direct exception-free launch/pause Memcheck tests
passed (2), with zero error exit; exact stale-row/head, target profile,
explicit pause admission and foreign ownership refusal exercised.
Generated phase conformance covered 2816 native transition/guard
observations. Actual launch custody TLC passed with four expected
mutant counterexamples; MemoryBackendSwap and MemorySwapRecovery passed
with the expected LateWriter negative. Contract mypy (128 files),
targeted memory modules and formal inventory passed. Source admission
still refuses at 18 legacy construction/effect sites. No production
activation or remote CI.

### Durable Native post-publication index continuation (selected manager)

The actual selected MemorySwapManager now uses ABI 4 index-step for
post-publication indexing, not its old Python batch decision reducer.
It checks the raw row, committed head and provider/profile together,
advances through the existing generated phase relation, and emits a
scoped batch, finish, stop or failure receipt. Results after a changed
row are refused, superseded generations cannot complete, and failure,
read-only or no-progress receipts cannot assert ready. Only a successful
zero-pending batch marks complete. The worker retains its provider across
the physical call, validates the receipt generation/provider and joins
terminal commit plus physical finish even if cancellation arrives after
durable completion. Raw JSON opaque fields are preserved. Python still
owns provider lifecycle, maintenance wake, error recording and the
worker loop; independent Native migration runner/resume remain open.

Validation: actual ABI 4 Portal extension rebuilt; 84 focused selected
bridge/portable/native store and binding tests passed (19 deselected),
including actual multi-batch provider I/O and cancellation while holding
the terminal receipt. Direct no-exception index-step Memcheck passed,
including invalid counts, provider mismatch, row CAS, trigger rollback
and supersession. TLC verified the index custody model and four expected
mutants (row, head, binding, failed result), plus generated swap phase,
launch custody and its four mutants, MemoryBackendSwap and
MemorySwapRecovery with expected LateWriter failure; 2816 generated
transition/guard observations match the portable relation. Contract mypy
(128 files), targeted memory modules and formal inventory passed.
Standalone executable and native resident drivers were rebuilt; nine
actual standalone dialogue/index refresh regressions passed. Source
admission remains refused at 18 old construction/effect sites; no
production activation, remote CI or full runner acceptance.

### Independent committed-generation Native swap worker

An actual new Native worker path transfers an owning provider operation
with the exact batch value through a constexpr FF/libuv work receipt.
The physical language ABI 9 adds a scoped optional Portal symbol to the
existing provider factory; the legacy manual index refresh contract is
unchanged. Describe is read-only (zero-sized private request) and must
match the real committed embedding profile before launch claim clears
pause. Each batch is bounded to 32 physical rows and rechecks the exact
job row, generation and profile before the effect. Native owns
published precommit recovery and generated indexing transitions; durable
failure/interruption record only the owned error field at the exact row
or supersede the stale generation. No Python manager is constructed in
this path. Work results preserve physical and durable submission
observations; provider operation ownership is joined before its image
retires. Added actual provider worker tests with the pinned legacy seed,
loopback embedding responses and real Portal import: multi-batch,
published recovery, joined pause, interruption, failure and explicit
resume, identity mismatch, unpublished refusal, terminal no-op. The
standalone worker path is real; common Resident slot/public resume,
shutdown scheduling and automatic recovery still need integration, as
does the full independent prepublication general-purpose provider
migration. No production activation or remote CI.

Validation: 17 actual independent worker/common dialogue/manual index
refresh tests passed (including all 8 new worker modes). The direct
no-exception durable index, worker-failure and published-claim cases
passed three targeted tests including Memcheck for failure and index
transactions. The generated phase relation matched 2816 exact
transition/guard observations; actual TLC passed the expanded index
custody model with six expected mutants and the existing launch model,
four launch mutants and root publication/recovery models. Contract mypy
(128 files), the physical Python facade and formal inventory passed.
Initial unsuppressed physical worker Memcheck found SSL thread-local
allocation losses; the worker now retires that state at the existing
OpenSSL thread cleanup boundary. With a fixed Python hash seed of 7,
actual two-batch worker and independent import-only process have exactly
the same remaining third-party losses: 240 definite bytes in 3 blocks
(pydantic-core), 0 indirect, 1696 possible in 15 blocks (rpds and
pydantic-core), 8 error contexts, only standard FDs at exit. No native
memory access failures were reported; this is not a whole-process clean
Memcheck result and no loss was suppressed to claim a pass. Logs:
`build/native-resident-cutover-direct/swap-worker-seeded-{import,physical}.log`.
Final worker crypto-cleanup regression passed all eight fixtures; rebuilt
the full selected extension and 86 focused bridge/portable/store/binding
tests passed (19 deselected). Source admission remains refused at 18
old construction/effect sites.

### Actual common Resident committed migration background owner

Mounted the independent Native FF worker in the real common Resident
with a generated Jacquard single-job slot (launch, active batch, joined
pause, interruption and exact retirement). The human configuration
registry and native/public CLI now admit `memory swap-resume <job-id>`;
startup of a postpublication job returns running status after the
durable launch receipt, then advances one physical batch at a time.
Duplicate resume of the same active job observes status, competing
resume/refresh and review admission remain exclusive, and status and
ordinary dialogue continue while the physical embedding request is held.
The exact cancellation joins the current batch before durable pause, and
shutdown cannot unload the language provider or release the runtime
root while a batch is in flight. A bounded 250ms SQLite read admission
on the asynchronous storage lane fixes observed status-query SQLITE_BUSY
contention with background catalogue commits; no resident thread wait.
Physical/provider and durable launch/settlement errors remain separate
typed evidence. No Python MemorySwapManager is constructed on this path.

Eight real socket/CLI cases passed (multi-batch, cancel/resume, cancel
of a terminal batch, pause racing shutdown, shutdown with root lease
held, failure/resume, missing physical capability and prepublication
refusal) and 18 related worker, actual common dialogue,
manual refresh and installed public CLI regressions passed. The generated
background phase and its payload custody model passed actual TLC with
three expected mutants (pause before join, batch after stop, retirement
while in flight). Full swap relation conformance matched 2816 observations;
existing phase/launch/index custody and failure mutants and root
publication/recovery models passed. Contract mypy (128 files), public
CLI modules, formal inventory, native configuration directory CTest
passed. Automatic cold recovery and the independent prepublication
provider/migration lifecycle remain open. No production activation or
remote CI.

Repeated the three main lifecycle scenarios three times (9 passes).
Actual pure-native common Memcheck with terminal resume/no-provider
refusal, normal generation and shutdown: zero definite, indirect or
possible loss and zero errors (`/tmp/pal-swap-background-native-memcheck.log`).
Actual common with the physical language image, a blocked batch, normal
turn and shutdown was also checked unsuppressed. It reached joined
process exit, standard FDs only, and reported 240 definite bytes in
3 blocks, 0 indirect and 1584 possible in 13 blocks, exclusively the
previously isolated pydantic-core/rpds import loss sites (6 contexts).
No invalid memory access was reported; the whole-process check still
exits 99 on those third-party reports, not a clean claim. Log:
`build/native-resident-cutover-direct/swap-background-shutdown-memcheck.log`.
Source admission still refuses at 18 legacy construction/effect sites.
Rebuilt the selected full extension; 86 focused selected bridge/legacy/
native store and binding tests passed (19 deselected). Configuration
directory payload TLC and its three expected mutants passed as well.

### Actual cold recovery of committed migration work

The common Resident's actual physical provider startup now joins a cold
FF catalogue scan before ready publication and transfers a unique
selected job into its existing Native background slot after ready. The
scan does not create a migration table or begin provider I/O; one
catalogue transaction validates the complete pending set, uses the
generated durable launch/Supersede relation for stale local jobs, refuses
ambiguous runnable rows before any mutation, and records the exact
head/raw-row observation for the unique unpaused published job. Foreign
unpublished work, paused current jobs and unsupported prepublication
work remain under their actual owner. The subsequent automatic launch
rechecks that exact row/head, the catalogue profile and the actual
provider identity, never clears pause, and does not scan human
presentation metadata/number bounds. A known launch refusal records only
its owned diagnostic at the exact still-current unpaused published row;
that transaction's receipt is distinct from physical and launch extent.
There is no retry of an unconfirmed generation publication or provider
operation.

Seven actual cold Native fixtures passed: automatic multi-batch, wide
opaque report, paused no-op, atomic ambiguity refusal, identity refusal
with actual durable error, shutdown/restart continuing remaining batches,
and no-table no-provision startup. The direct no-exception recovery
transaction test covers duplicate keys, exact raw row/head, profile
mismatch, multi-row trigger rollback, stale local supersession and
foreign deferral, with exact wide-number preservation. Final direct
recovery/failure Memcheck passed (2) unsuppressed. TLC passed the cold
selection payload model and five expected mutants; existing generated
phase, background custody, launch/index/failure checks and root
publication/recovery checks passed; 2816 generated transition/guard
observations match the portable relation.
Final real worker/background/manual-refresh/common dialogue regressions:
25 passed. Contract mypy (128 files) and formal inventory passed. Actual
cold automatic recovery under unsuppressed Memcheck completed its
multi-batch business assertions and reported only the previously isolated
Python extension import sites: 240 definite bytes in 3 blocks, zero
indirect, 1504 possible in 11 blocks (pydantic-core/rpds), six contexts;
standard FDs only, no invalid memory access. The whole-process check
exits 99 on those reports, not a clean claim. Log:
`build/native-resident-cutover-direct/swap-cold-recovery-memcheck.log`.
Source admission remains at 18 legacy construction/effect sites.
General prepublication migration, hot provider generation registration
and final independent Memory/Bootstrap composition remain open. No
production activation or remote CI.
Rebuilt final standalone and selected extension after classifying storage
trigger refusal separately from stale/guard in cold error recording; final
seven real cold recovery cases, two direct Memcheck cases and 87 focused
selected bridge/portable/native store and binding tests passed (19
deselected on the selected suite).

### Native prepublication data and exact fence custody (selected manager)

The ordinary selected swap manager now reserves a fresh candidate identity
and generated Retry/Snapshot transition in the native catalogue owner.
Native snapshot/cursor settlement, prepared candidate confirmation,
incremental replay and verification use separate typed admission,
physical and journal receipts with exact current head/raw row checks.
The physical provider remains responsible for its own preparation.
The candidate's actual profile and snapshot cursor are checked under
its writer lease. Verification receives read authority to the actual
live source fence token, checks source cursor, frozen marker and both
physical digests, and settles generated Verified; neither a boolean
from Python nor caller-supplied content proof can authorize this.
Recapture invalidates stale proof, and opaque journal data is preserved.
Reviewed Dreaming and the independent prepublication orchestration
remain unchanged.

The direct no-exception fixture exercises real SQLiteVec storage,
snapshot and replay commits with subsequent cursor settlement failure,
recapture, mismatched profile, missing fence, stale source and tampered
candidate digest, followed by repair and successful verification. It
passed unsuppressed Valgrind Memcheck. TLC checked the precommit payload
model extending the generated phase and all six guard-removal mutants
(exact row/head, physical acknowledgement, profile, fence, digest).
All prior swap custody and business checks passed, and 2816 phase/guard
observations matched the portable relation.

Rebuilt the full selected extension; 90 focused selected/portable/store
and binding tests passed (19 deselected), including the actual selected
manager's refusal to use the previous Python precommit phase reducer.
The independent common resident's existing recovery/background/worker
and ordinary dialogue fixtures passed (24, using the existing unchanged
common resident image). Native contract mypy (128 files), targeted
adapter mypy and formal inventory passed. Source gate remains refused
at 18 legacy construction/effect sites; final publication proof custody,
independent prepublication provider lifecycle and composition still
remain. No production activation or remote CI.

### Native publication proof and durable commit custody (selected manager)

Generation lifecycle ABI 3 joins ordinary publication to the actual
live source fence token. The selected adapter passes the identity and
physical lexical archive contribution, not a caller-calculated
publication guard, digest, index readiness, phase, or proposed job.
One native exclusive candidate reader/writer lease spans the real
profile, exact source and candidate content proof, unarchived revision
validation, retryable-index observation, integrity/space seal,
WAL checkpoint/durability, and catalogue transaction. The transaction
rechecks the raw Ready row, head, binding, frozen marker and source
cursor, then publishes the archive, head, provider binding and generated
Commit together. Only owned phase/readiness journal fields change;
opaque wide JSON survives. The seal and catalogue receipts retain
independent extents. The approved Dreaming path remains separate.

The direct exception-disabled real SQLiteVec fixture verifies refusal
without a fence, candidate mutation after Verified, incomplete lexical
rows, seal transaction failure and a committed seal followed by failed
catalogue CAS (archive rollback, unchanged head/Ready row), then an
actual successful publication with preserved wide report and correct
pending-index readiness. Final unsuppressed direct Memcheck passed.
The generated phase and payload publication custody model passed
actual TLC with seven expected guard mutants (row, head, seal, fence,
proof, archive and false readiness); earlier swap models and the 2816
transition/guard parity observations passed.

Rebuilt the full selected extension: 91 focused selected/portable/store
and binding tests passed (19 deselected). The actual selected manager
regression forbids the old Python digest/profile/seal and caller-facts
publication path and validates the joined receipt and archive. Contract
mypy (128 files), targeted adapters, formal inventory passed.
The independent prepublication provider lifecycle, maintenance
admission and common Resident workflow are still open; source gate
remains at 18 legacy construction/effect sites. No production activation
or remote CI.
Additional focused generation, native fence, maintenance, resource
lifetime and import-boundary regressions: 96 passed.

### Independent FF prepublication and physical generation contribution

Added the typed `swap_generation_facet` Portal contract and physical
language image ABI 10. The built-in SQLiteVec provider contributes
detached describe, private candidate full/delta preparation, lexical
data for the Native revision snapshot and committed binding confirmation.
It cannot allocate/publish a generation or advance a journal. Native
job creation allocates the durable identity from entropy, reads the
physical target profile and uses the catalogue create transaction;
it retains a separate creation receipt. Existing jobs enter through
the exact launch claim. Copy/first catch-up runs in a no-exception
FF/libuv worker, returning a move-only prepared continuation with the
exact raw journal row and no live repository or fence. The final joined
worker rejects stale continuation rows, holds the actual source fence,
replays the last delta, verifies both digests, publishes through the
common exact publication owner, checks the real committed binding and
joins fence release. Each native admission now accepts the retained
exact row, rather than relying on a preliminary read check alone.

Seven actual independent worker cases with the real Portal Python
provider passed: new native job with no table/manager, a late commit and
correction through the pinned independent legacy process between copy
and freeze, paused recapture/resume, stale continuation refusal,
physical identity refusal, catalogue publication rollback, and a
committed publication whose physical binding fails (no re-publication).
The rebuilt standalone and physical image ABI 10 passed existing
relocated-image/registry tests (8) and the selected extension's focused
suite (91, 19 deselected). Contract mypy (128 files), typed physical
adapter and formal inventory passed. Actual TLC verified the handoff
payload model extending the generated phase and four expected mutants
(unjoined fence admission, wrong retained row, stale publication and
false success without binding); all prior models and 2816 generated
transition/guard observations match.

The final direct native precommit/publication fixture passed unsuppressed
Memcheck. The actual independent physical worker completed publication
and joined exit under Memcheck (standard FDs only, no invalid accesses);
the whole-process check exits 99 on the same eight previously isolated
third-party contexts (240 definite bytes in 3 blocks, zero indirect,
1696 possible bytes in 15 blocks, pydantic-core and rpds). This
matches the independent import baseline exactly, not a clean
whole-process claim. Log:
`build/native-resident-cutover-direct/swap-generation-worker-memcheck.log`.

The common Resident has not yet mounted this prepared continuation,
maintenance/sleep admission, replacement provider generation or index
handoff; the actual public source gate remains refused at 18 old
construction/effect sites. No production activation or remote CI.
Final rebuilt common resident recovery/background/worker and ordinary
dialogue regression: 24 passed. The next common workflow also needs
exact durable prepublication failure recording (the standalone worker
currently returns the typed refusal and known durable effect extents).

### Common Resident generation workflow and exact maintenance lease

Mounted the independent generation worker in the actual configured
standalone Resident. Human `memory swap <provider>` and
`memory swap-resume <job-id>` select the declared SQLiteVec provider
generation path (committed jobs continue on the existing native index
slot; unmounted target identities are refused). The public native CLI
and installed Python argument launcher use the same closed human
configuration contract. The new generated background phase owns
the copy, local operator notice delivery receipt, prepared continuation,
exclusive Resident maintenance claim, final worker, exact release,
pause and retirement. The narrow owner-loop ingress can request only
the Memory control lease. Ordinary dialogue stays live during copy;
the real kernel admission excludes new model execution until final
work and actual provider factory replacement join. Side/control
operations cannot enter that maintenance window. A successful physical
publication with failed binding, unknown publication/fence state or
unconfirmed release fails closed rather than admitting a fresh turn.
The known finalization error is recorded through an exact raw-row/head
catalogue transaction; no failed publication is reissued. Shutdown
joins the actual worker and root/image custody, and does not launch
index work after its quiescence latch.

Seven actual private common-runtime cases cover new native CLI start
(with a real ordinary turn while copy is held and no model call while
the final fence is held), resume, exact joined cancel then indexing
resume, atomic publication refusal, external-notice refusal before
fence, committed bind refusal/fail-closed shutdown and shutdown racing
the final worker. The complete related actual common/independent
generation/recovery/background/worker/dialogue group passed (38).
Generated topology check and TLC passed the new background phase and
payload custody model, including five expected mutants (hold, notice,
joined pause, mount and stop), all earlier swap models and 2816
generated durable relation observations. Contract mypy (128 files),
typed CLI adapter, formal inventory and configuration directory
driver passed.

Actual standalone no-Python common dialogue/config lifecycle
Memcheck: zero definite/indirect/possible loss and zero errors.
Actual common generation migration plus indexing and dialogue with
the physical image completed its business assertions and process
shutdown, standard descriptors only, no invalid accesses. Its
unsuppressed whole-process Memcheck exited 99 on pydantic-core/rpds
allocation contexts (240 definite bytes in 3 blocks, zero indirect,
1664 possible in 15 blocks, nine contexts), not a clean claim.
Log: `build/native-resident-cutover-direct/swap-common-generation-memcheck.log`.

Still open: actual generic provider hot registration and attach/detach,
unsolicited external sleep notice, immediate start acknowledgement
before the copy join, exact known failure recording on all early copy
paths, automatic prepublication recovery and final independent Memory
composition. The local route notice is acknowledged over the real
configuration socket; external last-user route without a mounted
unsolicited port is explicitly refused, not silently treated as
notified. The original source gate remains refused at 18 old
construction/effect sites. No deployment or remote CI.
Final coherent standalone build and rerun of the seven generation
cases passed after tightening uncertain-fence fail-closed admission.
Full selected extension rebuilt: 91 focused selected/store/binding
tests passed (19 deselected); native configuration roster, maintenance
CLI and import-boundary regressions passed (43). Installed/public
configuration handoff, including offline swap refusal, passed; the
initial related run without the selected extension had 19 explicit
skips, and the relevant maintenance/import fixtures were rerun with
the coherent extension above. Production source admission still 18.

### Immediate durable Memory launch and joined online copy cancellation

Split the actual common Native generation workflow into explicit
admission and copy command types. Native creation and exact launch
claim return the durable job identity/phase before the physical copy
starts; the operator receipt delivery owns a fresh scoped notice
sequence and transfers the move-only admitted continuation into the
copy FF command. A lost or stale delivery does not start a copy.
While the real copy is in flight, ordinary dialogue, status and
idempotent resume remain independent; matching cancel waits for the
copy receipt before committing durable pause. Shutdown joins the
in-flight copy, records interruption, and a competing joined pause
wins without a finalization or new index request. Copy and finalization
share the fact that the observed raw row is the only error-record
authority. A committed reservation with failed cursor settlement uses
its actual reservation row; unknown extents do not authorize guessed
journal writes. A new exact launch of a failed unpaused prepublication
job clears its old diagnostic before the immediate reply, retaining
opaque report data. The failure presentation includes the durable job
identity if one is known.

Actual private common-generation and standalone FF worker regressions:
18 passed, including immediate native CLI response before the held
physical copy, exact active resume, joined cancel/copy-resume, physical
copy failure with durable error and resume, lost launch delivery with
no copy, and partial snapshot commit/cursor-settlement refusal with
failure recorded on the actual reserved row. Two additional actual
shutdown/copy cases passed (ordinary joined interruption and an exact
cancel racing shutdown). The rebuilt selected extension passed 91
focused selected/portable/native store and capability binding tests
(19 deselected). Actual no-exception launch-claim fixture including
unpaused-error retry passed unsuppressed Valgrind Memcheck. Existing
generated relation conformance matched 2816 observations; the updated
generation background topology and payload model passed actual TLC
with seven expected mutants, including no copy before notice and no
pause before physical copy joins. Contract mypy (128 files) and formal
inventory passed.

Native start no longer waits for the entire copy. Remaining Memory
work includes the generic provider registry/live attach-detach,
external unsolicited notice port, automatic prepublication cold
recovery and final independent composition. Source admission remains
refused at 18 old construction/effect sites. No production activation
or remote CI.
Final actual common recovery/background/worker/dialogue regressions:
24 passed; no missing native image or driver skips.

### Actual cold prepublication Memory recovery and writer fence custody

The real common Resident now recovers an abandoned physical source
writer fence under its root lease, before readiness, even for a
mounted review provider without index refresh. A failed or uncertain
fence recovery refuses startup. For providers offering both generation
and index operations, the Native catalogue transaction selects an
unpaused exact prepublication or committed-index observation, refusing
mixed eligible jobs atomically before stale-row supersession. A
prepublication job needs the currently mounted source and target
binding and an absent persisted human reply route. A known existing
route defers automatic admission, rather than inventing a notice.
The actual worker checks the route before and after physical describe
and again before final freeze under the exact maintenance lease.
Known refusals record their error on the actual raw job row with
preserved failure extent. The cold path uses the same joined FF
background owner as explicit human maintenance; paused and foreign
jobs retain their original state. Its postpublication handoff enters
the index slot on the exact committed raw row and head, independently
of the human-facing status decoder and opaque wide report data.

Coherent standalone build and 56 actual focused regressions passed,
including 12 cold prepublication cases: completion, wide report,
abandoned source fence, paused job, persisted notice deferral, route
arrival during describe or during copy, incompatible physical identity,
mixed ambiguity, joined shutdown and restart, held writer refusal,
and recovery without index capability. The selected extension was
rebuilt and 92 selected/store/facet tests passed (19 deselected).
Direct native exact-recovery store tests passed unsuppressed Memcheck
(including possible leak checks and file descriptor tracking).
The full Native Memory swap checker passed actual TLC and all expected
mutants including the five new cold selection/admission/freeze mutants,
and matched 2816 exact transition/guard observations. Contract mypy
(128 files) and formal inventory passed. No claim of whole-process
leak freedom is made for the optional physical language image.

Remaining Memory ownership work: generic provider declaration and
exact live attach/detach, unsolicited external notice, and final
independent composition. Strict source gate remains refused at 18
old construction/effect sites; no deployment or remote CI.

### Generic cold-declared physical Memory provider roster

The actual language descriptor schema 3 accepts a closed set of
unique named review providers, while schema 2's singleton is converted
to the same value roster. The host observes the exact published
catalogue identity and mounts only its declared module. It does not
import unselected declarations or interpret descriptor order as a
selection. Missing, duplicate, invalid or unsupported capability
declarations refuse explicitly. Provider-roster presentation now
distinguishes declared, committed and exact mounted factory identity;
a changed generation cannot be reported as mounted. Proposal staging
and cold review selection use the actual committed provider ID. The
existing L3 directory provider-name validator is shared without
altering its generated topology. SQLite-specific inventory, index
and generation capabilities still enforce their native schema and
the explicit SQLite identity. This is generic review registration,
not yet generic physical indexing or live attach/detach.

Coherent standalone build and actual language image built successfully.
Eight actual roster cases passed (selected SQLiteVec or another
declared identity, missing binding, duplicate, invalid ID, unsupported
index declaration, absent mount and changed binding); related actual
review, generation, recovery and dialogue fixtures passed. The initial
51-test related run had 50 passes and one index retry failure: live
diagnostics proved the fixture had retained deleted WAL/SHM descriptors
after a raw filesystem copy of an open SQLite database. A copied
checkpointed image had clean integrity and correct rows. Explicit
fixture connection closure before the raw copy fixed the ownership
violation. Repeated focused roster and all index refresh cases passed
(16). Rebuilt selected extension L3 directory tests: 30 passed.
Generated L3 binding relation conformance and real TLC phase/safety
models passed, with all eight expected mutants. Contract mypy
(128 files), formal inventory and diff checks passed.

Remaining Memory work: exact scoped physical binding/retirement and
live registration and attach/detach, provider-neutral index and
generation operation custody, unsolicited external notice and final
independent composition. No deployment or remote CI.

### Exact provider-neutral index operation binding and status observation

Physical language ABI 11 makes every index operation own its exact
runtime root, provider and generation. The native inventory lane
observes the actual committed catalogue binding before a refresh,
passes the exact provider to the operation, and validates the
successful receipt and catalogue after the effect joins. A changed
binding before the effect is a refusal; a changed binding or wrong
successful receipt after it is an unconfirmed outcome. No core
branch chooses SQLiteVec for human index refresh, committed migration
launch or status presentation. The explicit declared refresh capability
is verified at mount; the optional swap-index and generation
contributions are independently resolved. The cold scan now carries
the actual index operation binding and a distinct prepublication
capability bit, and refuses a mismatched scope before any stale-row
mutation. The committed index runner checks the exact operation binding
before physical describe and verifies the profile in the launch claim.
The SQLite-specific inventory and embedding migration schema are kept
separate from this provider-neutral operation contract.

A real alternate physical index fixture owns a different local index
table, and demonstrates human bounded refresh and cold continuation
through the actual common Resident; wrong-name requests do not invoke
the fixture, wrong successful receipts and changed post-effect binding
report unknown extent, and subsequent stale binding refuses before
another write. The physical fixture does not stand in for a production
alternate provider or claim generic cross-provider generation transfer.

The first related 71-test run found a genuine status observation race:
an Indexing row was read before terminal commit, but its callback
joined after the background slot retired, reporting that old row as
not running. The actual durable row was Complete. Native status now
carries the read's active admission, and joins one fresh read if that
exact slot retires before the callback. Idempotent active-resume
observations use the same rule; no mutation is repeated. Final
coherent actual regressions passed (60, including all provider roster,
index refresh, background, generation and cold recovery cases).
Five additional fast status retry races passed. Independent worker and
other related cases passed in the initial run (69 passes, one selected
extension skip, one status race as described). Rebuilt selected
extension: 45 store/directory tests passed. Direct exact scope guard
tests passed unsuppressed Memcheck. The full Native swap checker
verified 2816 exact generated transition/guard observations and actual
TLC models, including stale scope atomic refusal and the new status
observation model, with both new expected counterexamples. Contract
mypy (128 files), formal inventory and diff checks passed.

Remaining Memory: actual scoped physical binding/retirement and live
attach/detach, cross-provider prepublication generation effects,
unsolicited external notice and final independent composition. Strict
production source gate is still refused; no deployment or remote CI.

### Actual common Resident uses the generated L3 binding owner

Physical language ABI 12 adds the typed read-only `review_binding_facet`
and a detached FF operation. Cold startup obtains the exact catalogue
selection, claims its actual native L3 mount ticket, and begins the
generated binding phase. The worker observes the catalogue before and
after the physical repository receipt. Only an exact successful
provider/generation/repository-generation/readiness receipt settles
the binding and publishes the factory. Incorrect identity, missing
physical repository or changed catalogue aborts and withdraws that
exact claim. SQLiteVec proves read-only repository/schema availability
without creating storage or claiming embedding identity; it does not
claim embedding service health. Existing physical final-generation work
already returns the exact committed candidate binding receipt; the
common owner consumes it to settle the generated binding under the
active mount ticket and replace the factory, with no duplicate physical
bind. Common operation admission and roster presentation check the
actual L3 membership/selection. Joined shutdown releases the exact
ticket before retiring the physical language image.

Coherent standalone and physical image build passed. Actual provider
roster and index refresh regressions: 23 passed, including new wrong
physical repository generation, changed catalogue during physical
observation, and missing repository refusal before readiness. Actual
review, generation and both cold recovery related regressions passed.
The generated L3 binding relation and actual TLC phase/safety checks
passed, including all eight expected mutants. Contract mypy (128
files), formal inventory and diff checks passed.

Remaining Memory: dynamic declared-provider attach/detach using
the actual native roster, cross-provider prepublication effects,
unsolicited external notice and independent composition. No
production activation or remote CI.

### Actual live declared Memory provider attach/detach

Added the existing human-only configuration methods `memory.attach`
and `memory.detach` and direct Native CLI routes, not model tools.
They use the same exact Native Memory configuration lease and
idle admission as existing lifecycle operations; active review,
side work, dialogue or migration prevents admission. Physical image
ABI 13 distinguishes a selected generation binding from an explicitly
unbound factory registration. The active provider cannot be detached.
An active attach rechecks the actual physical bound repository under
its original L3 mount ticket. An inactive declared provider gets an
owning factory and exact generated membership claim, held unpublished
during its FF physical observation. The worker validates the committed
anchor before and after the observation; a refused, malformed or
changed receipt withdraws exactly that pending claim. An unbound
factory cannot mint physical review, refresh, indexing or migration
operations. The native roster presents it as a mounted capability,
not an active generation. Detach and idempotent operations re-observe
the actual committed anchor and check exact membership before
retirement; a provider which became committed cannot be detached
by its stale unbound ticket. Shutdown joins pending attachment,
withdraws every exact membership, and retires the shared language
image only after its owned factories and operations are gone.

Actual live provider lifecycle fixtures exercised native attach CLI,
the pinned independent legacy detach CLI, active protection, repeated
idempotent mount/detach and fresh mount, failed physical proof and
rollback, invalid unbound-ready receipt, changed catalogue during
attach or before detach, missing declared module, refusal to invoke an
unbound provider, and shutdown during a held physical observation.
Final related actual regressions passed, including the new refusal
during the real online generation copy. Direct configuration directory
driver passed with zero heap blocks and only standard descriptors
at exit under unsuppressed Valgrind Memcheck. Generated L3 binding
relation and phase/safety TLC plus seven new mount custody mutants and
all eight existing mutants passed. Configuration directory TLC and
three expected mutants passed. Contract mypy (128 files), formal
inventory and diff checks passed.

Remaining Memory: live addition of previously undeclared provider
modules through the actual plugin ownership contract, cross-provider
prepublication generation work, unsolicited external notice, and final
independent composition. This stage does not implement arbitrary
module import commands or widen model/tool permissions. No deployment
or remote CI.

### Actual cross-provider generation transfer

Physical language ABI 14 makes a generation contribution carry an
owning scope with source runtime/provider/generation and a separate
target provider ID. The Portal generation call receives both provider
identities. The common resident accepts only its active exact source
and an actually mounted target with generation and index facets.
An explicitly unbound target has no ordinary review/index authority,
but may supply the scoped candidate preparation operation. The
native launch checks the operation binding against the durable job
before physical describe, and the catalogue claim checks the
current source identity again afterwards. Source and target identities
are checked independently through exact row adoption and failure
recording. The built-in physical SQLite provider uses the actual
source binding for describe/prepare/replay and the target binding
only after publication; the native catalogue remains the sole
publication authority.

On cross-provider commit the actual common owner prepares both
replacement factories, settles the exact target mount using the
joined physical binding receipt, retains the old source membership
as an unbound factory without its retired generation authority, and
continues indexing through the newly bound target. No factory is
published from an uncommitted candidate or a wrong physical receipt.
The provider-specific implementation still must support the canonical
native storage layout; this is not a generic arbitrary database
conversion service.

Five actual cross-provider cases passed, with a second provider ID
using the real physical SQLite implementation: round trip including
actual ordinary dialogue while copying, failure and resume, joined
pause/resume, interrupted cold job then explicit target attachment
and resume, and committed binding refusal without false rollback.
Actual generation contents and ready index rows, source/target
catalogue identities, source retirement, active factory replacement
and subsequent old-provider detach were verified. The final focused
related actual regression set passed (68). Rebuilt selected
extension store/directory tests passed. Direct cross-provider stale
source claim and exact failure recording passed unsuppressed Memcheck.
Actual TLC and 2816 generated transition/guard comparisons passed;
a new payload transfer model caught changed source, changed target
mount, wrong physical identity and unbound-release mutants.
Contract mypy (128 files), formal inventory and diff checks passed.

Cross-provider automatic prepublication cold restoration remains
open, as does live new declaration registration, unsolicited external
notice and final independent Memory composition. Strict source gate
still refuses the 18 old construction/effect sites. No deployment or
remote CI.

### Automatic cold restoration of one declared cross-provider target

The cold catalogue scan now separates the exact committed source and
its actual index capability from the set of declared generation
targets, without importing the inactive roster. The native
transaction recognizes a unique unpaused cross-provider candidate,
only when the actual source provider/head and notice-free facts
permit automatic recovery. It still refuses mixed runnable jobs
before stale-row supersession. A source with no index contribution
may recover a generation targeting a distinct provider; any committed
index job without the active index facet is separately deferred.

Only the selected durable job authorizes target restoration. Cold
startup reuses the same exact unpublished attach claim, FF physical
unbound proof and rollback used for human attach. It requires the
actual target generation and index facets before publishing that
restored mount; missing module or capability withdraws its precise
claim, then records the truthful diagnostic on the original exact
unpaused job row. No target copy occurs. The native generation
background receives the original raw observation and rechecks route
and durable identity before copy/freeze. Paused, foreign, ambiguous
or notice-requiring jobs do not import or mount an inactive target.
A published cross-provider target uses the actual committed binding
and resumes only indexing on cold restart.

Actual cross-provider fixtures now include automatic interrupted
recovery, source without its own index facet, persisted notice
deferral with explicit later resume, paused job, missing target
module, missing physical generation/index facet, mixed ambiguity and
postpublication binding refusal followed by cold target index
recovery, as well as round trip and failure/pause resume. Coherent
standalone related regression set: 66 passed; rebuilt selected
extension store/directory tests passed. Direct exact cold scope
fixture passed unsuppressed Memcheck. Actual TLC and 2816 generated
transition/guard comparisons passed; the additional target recovery
payload model catches seven wrong-selection, eager load, wrong
physical proof, stale row and route mutants. Contract mypy (128
files), formal inventory and diff checks passed.

Remaining Memory: live addition of previously undeclared plugin
contributions, actual external unsolicited maintenance notice, and
final independent service composition. Strict source gate still
refuses 18 old construction/effect sites. No deployment or remote CI.

### Physical sleep notice receipt edge

The reusable physical provider registry now supports an explicitly
opted-in fixed Memory sleep notice. One provider-owned exact selected
route snapshot survives terminal presentation, without reconstructing
delivery authority from persistent JSON or allowing arbitrary outgoing
content. It shares the original bounded physical credit and receipt
queue; stale snapshot/mount, unknown target, unsupported capability and
physical failure refuse explicitly. Ordinary presentation cannot use
the maintenance kind. The existing legacy sleep notice text is
compared in the regression.

Private physical provider regression: 15 passed, including actual
provider lane held rendering before receipt, failed render, retired
mount, unobserved cold route and stale selected route. Contract mypy
(128 files) and targeted strict mypy (2 files) passed. This does not
yet connect the Native maintenance lease or enable real deployed
providers; the strict production source gate remains unchanged.

### Actual common Resident maintenance notice and closing custody

The independent executable now takes the maintenance lease before a
separate FF route observation and optional fixed human sleep notice.
The generated generation background relation owns InspectingNotice
and DeliveringNotice before Finalizing. The physical language ABI 15
advertises notice capability at mount; Portal carries only the exact
notice ticket and matching route facts. The actual mounted channel
reuses the physical receipt queue and the retained, explicitly
selected persistence handle. Other route snapshots cannot overwrite
it. No arbitrary presentation string, new reply token, or detached
address resolution has been introduced. The final worker rechecks the
identical durable external route before acquiring the writer fence.
Absent route and local operator delivery retain their old contracts;
a failed physical receipt never becomes a successful no-route proof.

While the hold is active, new human ingress remains buffered rather
than rewriting the last-user route. The actual shutdown regression
exposed a preexisting Resident view-comparison omission: quiescing did
not participate in revision equality. The owner now observes the live
close latch even before its publication tick, and the generation
continuation joins the exact notice before releasing the lease without
starting final work after stop. Pause uses the same joined boundary.

Actual common resident and language-image fixture verification:
76 related tests passed, including delivery before freeze, failed
delivery, changed route after delivery, buffered ordinary input,
pause, and shutdown during notice. Independent actual no-exception
resident CTest passed; direct Memcheck had no access errors or
definite/indirect loss (200 bytes still reachable). Actual TLC with
the regenerated phase and custody models passed, along with 2816
existing native transition/guard comparisons and four new expected
notice proof counterexamples. Contract and targeted strict mypy and
formal inventory passed.

Unsuppressed whole-process Memcheck of the actual notice, migration,
index and continued ordinary dialogue completed behaviorally, but
exited 99: 240 bytes definite loss in three Pydantic extension
module-import allocations, zero indirect loss, 1584 possibly lost
bytes in the Python extensions, 3 standard descriptors, and no
invalid accesses in the log. An independent current environment
import-only run (pydantic_core and jsonschema) reproduces 240 bytes
definite loss, matching the older whole-process image result. This
is not a clean whole-process leak gate.

Cold automatic prepublication recovery still requires no persisted
route: a fresh physical instance does not fabricate an authenticated
reply target from JSON. Production provider registration/opt-in,
new module contribution registration and final full public Native
composition remain open. The source gate still reports 18 old
construction/effect sites. No deployment or remote CI.

Final related cross-provider, cold prepublication, provider lifecycle
and common generation regression: 47 passed. The cold refusal keeps
its original diagnostic even if the newly observed route disappears
before final work; it cannot be promoted to notice-free authority.

### Actual runtime-installed channel package admission and physical import

The common configured Resident now observes the real
`channel/providers` installation directory in addition to generic
plugin channel declarations, under the retained root/package lease
and the same SQLite endpoint inventory transaction. The exception-free
cold TOML reader observes only manifest identity/version/enabled and
an explicit `native_physical` channel contract (types and module).
It does not import a legacy provider entrypoint or read credentials.
Duplicate physical/plugin claims, malformed or symlinked manifests,
and wrong adapter identity/version/module refuse before any physical
effect; archive directories do not claim an endpoint. Disabled actual
installed declarations do not initialize Python.

The optional language image can now bind the standard installed
package layout through `pal.channel.native_installed_provider`.
After matching the Native-selected provider identity, it loads only
the package-local `native_physical.py` contribution in an isolated
namespace and checks its explicit registration against the manifest.
A normal physical registration retains its native mount ticket until
the existing exact queue/cleanup receipt; relative imports work
without shadowing installed SDK modules, and no legacy provider
manager or runtime entrypoint is constructed. Physical declarations
remain stable until the language image retires, not an implicit
online package reload.

Actual standalone Native image tests now exercise the real installed
manifest path and installed package-relative contribution, including
disabled/no-interpreter, conflicting declarations, wrong module,
wrong version, legacy-only package, archive, symlink, missing or
wrong registration and partial startup cleanup. Combined related
Channel/physical-provider/plugin-roster regressions: 87 passed.
Rechecked installed contribution cases: 5 passed. Unsuppressed
Memcheck disabled installed provider case passed with no error or
definite loss. Strict mypy now includes the three physical facade
modules (131 source files); formal inventory and diff checks passed.
Architecture checks: 22 passed, one existing dynamic-access inventory
gate still fails on unmodified old Channel/Core/Execution/LLM sources;
no new facade entry was reported, and the baseline was not broadened.

Shipped Telegram and WebSocket provider implementations still need to
supply the explicit native physical contribution and full parity;
the installed-package machinery is now actual, not a fixture plugin
manifest substitute. Explicit cold language registry and final
public Native service composition remain existing gates. No deployment
or remote CI.

### Actual installed Telegram human physical contribution

Telegram provider 0.3.6 now ships the actual native physical contribution
in its installed-package manifest and wheel. The selected physical
facade reads only its exact endpoint's private settings in read-only
mode, reuses the existing Telegram SDK polling and pairing, and
preserves pending updates on mount. Native receives normalized human
text or inline image bytes; provider credentials, file ID/path,
actor and reply-target facts remain outside the semantic body. Rich
image captions stay ordinary input rather than slash commands.
Unpaired input never enters the Native queue. Unsupported non-image
artifacts produce an explicit physical human refusal, not a
caption-only successful turn.

The provider sends its receipt reaction without accumulating a
portable status outbox. Ordinary streaming fragments retain the
existing Telegram batching behavior and terminal delivery waits on
the actual SDK send. The fixed maintenance notice uses the exact
already observed provider-owned handle. An ambiguous send failure
is not replayed; a definite Telegram entity-parse rejection alone
permits plain-text formatting fallback. Startup requires the actual
polling/auth receipt, and failed SDK cleanup reports joined failure
rather than falsely withdrawing physical ownership. Registration
can supply a bounded cold lifecycle interval for SDK setup/retirement;
it does not alter the common steady-state delivery credit/deadline.

The native contribution does not initialize or consume the old
interaction store or its legacy callback/input handlers. The actual
Native graph is not yet a full artifact/UI/control replacement:
non-image artifact exposure, Native Memory review card projection
and remaining status/UI parity are open. The legacy provider
entrypoint and ordinary legacy behavior remain unchanged.

Actual installed Telegram package tests run the standalone Native
executable and actual provider code against a private SDK substitute
with no real credentials/network effects. They cover text/control,
image and no-vision, unsupported attachment, pairing and opaque
metadata isolation, startup failure, unknown-send failure, and
cleanup failure; direct provider/queue tests check fixed maintenance
notice, preview aggregation, and typed formatting fallback.
Final related physical Channel regression: 92 passed; exact final
Telegram subset rechecked (9 passed); legacy Telegram regression
59 passed; release packaging 8 and import/port boundaries 15 passed.
Strict contract mypy (132 files) and targeted provider mypy passed.
Both private provider wheels built and passed existing artifact
validation; the final Telegram wheel contains the exact native
contribution and manifest. No real channel send, install, restart or
production activation; the complete resident source/release gate
remains open.

### Actual Telegram Native Memory review presentation

Telegram 0.3.7 now supplies the current Native Memory-specific
interactive projection through the actual installed physical provider.
A bounded provider-local UI owner parses only the Native Memory card
kind and holds the exact chat/thread/actor, current physical message
IDs and opaque button/input tokens. It never resolves those tokens
to decision arguments and never loads the old interaction store.
The current native durable review owner remains responsible for
revision, actor and action validation and all publication.

Review details use the provider's existing text renderer or a single
intact UTF-8 document when oversized. Keyboard and ForceReply receipt
IDs are acquired physically before publishing any local selection
mapping. Replacing or resolving a card removes old local selection
authority before revoking its keyboard; failed physical presentation
cannot publish a new mapping. Selection admission is one attempt for
that card revision, and unconfirmed admission requires explicit reopen.
Replies to old Memory correction prompts are refused instead of
becoming an ordinary model message. An expired physical mount may
reopen the durable review, but does not reconstruct UI authority
from stored legacy callback data.

Actual standalone installed Telegram tests against the private SDK
substitute now exercise complete reject/finish and edit/field/whole
value correction/reject/finish sequences using the real native
review owner. Final durable review state matches the independent
legacy oracle, and unrelated proposal state is unchanged. Wrong
message, wrong thread, different paired group actor, stale callback,
wrong actor correction and stale correction are refused; no review
body or correction reaches the subsequent model request. Direct
projection test checks oversized document delivery, wrong interaction
kind and unknown keyboard receipt without selection publication.
Related Telegram/Memory review/physical queue regression: 51 passed.
Strict contract mypy (132 files), targeted provider strict mypy and
diff checks passed. Final private Telegram 0.3.7 wheel contains the
exact native card contribution and passes the existing package
artifact validator. No real Telegram messages, install or activation.
Other interaction types, non-image artifact exposure, remaining
status/UI parity and the public Native composition gate remain open.

### Common Native cold composition from installed Channel and Memory declarations

The actual configured independent Resident now supports an installed
physical language plan without a hand-written descriptor registry.
Only the interpreter and explicit import roots are provided to the
fixed lazy language image. The resident first acquires the real root
and package lease, checks the endpoint migration marker, then observes
installed Channel declarations, native Memory contributions and
plugin desired state without importing code. It validates duplicate
identity and supported dependency contracts and the exact committed
Memory provider before creating domain owners. Disabled and missing
committed declarations fail rather than silently leaving an active
Memory generation unbound. The same owning lease moves into the host
with root/package inode re-observation and exact close evidence.
Actual channel endpoint/manifest admission and physical Memory
generation binding remain independently verified at mount.

The built-in SQLiteVec L3 plugin 0.1.1 supplies its actual physical
Memory declaration in the installed plugin manifest. Its existing
scoped native review/index/generation facade is reused; no Python
MemoryService, plugin runtime or second registry is instantiated.
The same lazy physical image can now compose both actual installed
Telegram and SQLiteVec Memory contributions from their respective
manifests. Unselected/disabled declarations need not initialize
Python. Explicit fixture registry mode is retained as a mutually
exclusive oracle/diagnostic path, and the generic lazy image loader
is shared by the cold composition and existing offline embedding
facade.

Final coherent actual standalone regression: 39 tests passed including
installed Telegram ordinary/image/Memory review, installed SQLiteVec
index refresh against the independent legacy oracle, both actual
facades on the same language image, disabled/no interpreter, malformed
or duplicate declaration, missing/disabled committed Memory binding,
extra unsupported dependency, retained root/package lock and endpoint
migration refusal. Related native plugin roster/index/embedding
regression: 27 passed. Unsuppressed disabled physical mount Memcheck
passed for both installed and explicit registry modes (no definite
loss or errors, no libpython mapped). Contract mypy (132), formal
inventory, release packaging/import/port boundaries (23) and diff
checks passed. No new state-machine topology. The production source
gate still reports 18 legacy composition/effect sites; live addition
of previously undeclared Memory contributions and complete public
Resident composition remain open. No deployment or remote CI.

### Explicit live admission of installed Memory declarations

Existing human `memory.attach` in installed composition now observes
current enabled/non-removal-pending declarations using the shared cold
projection on the FF configuration worker. Exact root/package admission
and the configuration lease cover observation and physical mount. The
resident publishes the new roster only if every mounted provider is
still exactly declared and every previously observed provider, plugin
and module retains its pinned lineage. New distinct contributions can
be attached without restarting; a removed declaration can be detached
using its retained factory. Changed module versions cannot pretend to
replace a cached interpreter module. No new installation procedure,
implicit import, or existing-module hot reload is implemented here.

Coherent native build succeeded. Actual configured standalone tests
cover new and disabled declarations, physical mount/idempotence,
removed and changed lineages, changed package-lock inode, and a held
mount joined before shutdown. Related installed composition, Memory
provider lifecycle/roster, cross-generation and index refresh suite:
52 passed, including all three new scenarios. Strict contract mypy
(132 files), formal inventory and diff checks passed. Existing generated
configuration/mount lifecycle topology is unchanged; new payload guards
are exercised by actual integration tests, not claimed as TLC proofs.
Production source admission remains refused at 18 legacy sites.
No deployment, remote CI or production change.

### Native human-control text on actual physical channels

The actual resident now publishes an owning `ControlText` frame for
model list/effort/advice/selection, control catalogue, log state and
activity/usage status. The local socket converter retains its existing
JSON diagnostic text, while the physical language converter transfers
only the human projection with the exact physical extent. Ordinary
model output is not classified or parsed as control text. No business
routing or persistence is moved into the provider. The physical image
ABI advances to 16 for the changed native frame layout; the Python
physical tuple contract is unchanged. Confirmation is only advertised
for an admitted pending selection, distinguishing direct and compact
selection. Unreported usage is not presented as measured zero tokens.

Actual installed Telegram offline SDK dogfood executes the native
control panel, model list and target effort, model advice/confirmation,
think update, status before and after an ordinary request, and clean
exit. The provider receives actual human-readable text with exact
command placeholders preserved through its Markdown renderer. The
model wire contains the ordinary input and the chosen effort, not
human control presentation. The persisted selected endpoint and
channel declaration are checked independently. A first SDK fixture
attempt exposed Markdown escaping in assertions; the updated fixture
observes the actual render and logs mismatches before orderly exit.
Coherent build and 61 related actual socket, physical image, native
adapter, installed Telegram and model switch/recovery tests passed;
strict mypy (132), formal inventory and diff checks passed. No new
state-machine topology. Source admission still reports 18 legacy
composition/effect sites. No deployment or actual Telegram messages.

### Combined Native owner verification (physical image ABI 16)

Coherent build at development commit 2085293e, directory
`build/native-resident-cutover-direct`: GCC Release, Lease checking
enabled, exception-disabled model targets, independent resident,
HTTP, IR and physical language image. Rebuilt all 84 outstanding
targets and ran the complete registered native CTest inventory:
115/115 passed. Four actual shape images, independent SDK and stream
corpus regression: 420 passed, no skipped tests. Re-ran the seven
selected actual TLC cases for Channel hub/provider cleanup and Memory
maintenance/ownership with the hash-verified v1.7.4 jar; four safety
models and three expected counterexamples passed, in addition to
the generated-relation inventory. This is not the full TLC suite.

Unsuppressed Valgrind run of the actual independent common Resident
socket dialogue, model/configuration operations, startup/restore and
exit passed twice with zero definite, indirect or possible loss,
zero reported memory-access errors and zero suppressions. The process
still retained 3,523 bytes in 12 blocks (dynamic loader/CCTZ cache);
this is not a whole-live-plugin Memcheck certificate. The previously
isolated third-party Python image import losses remain an explicit
separate release issue. Logs: /tmp/pal-native-cutover-stage-combined-build.log,
/tmp/pal-native-cutover-stage-combined-ctest.log,
/tmp/pal-native-stage-common-memcheck.log,
/tmp/pal-native-stage-shapes.log, /tmp/pal-native-stage-tlc.log.

The public thin launcher now supplies the exact installation's Python
launcher spelling and Pal package root as optional installed-language
location facts at the native exec boundary. It imports no old business
owner and cannot resolve Python via ambient PATH/PYTHONPATH. This is
only the future installed graph's location handoff; native admission
still owns whether any language image is initialized. Missing location
refuses without Python fallback. The actual incomplete public `run`
continues to refuse before touching the runtime; it is not switched to
the partial dialogue graph. Public launch, source audit and native
configuration handoff suite: 36 passed with the pinned legacy oracle
provided. Strict contract mypy (132) and diff checks passed. Source
admission remains refused at 18 old composition/effect sites.

### Installed declaration authority without a language image

The common Native bootstrap now takes an owning optional
`InstalledComposition` declaration-authority value. Its presence is
independent of the optional physical language factory, so a pure
Native configured graph uses the exact same root/package lease,
installed declaration observation and committed Memory admission even
when no language image exists. The owner retains this choice as one
optional value, not a separate mode flag coupled to a moved pointer.
The language-backed executable and explicit fixture registry preserve
their existing composition contracts. Any enabled physical declaration
requiring an absent factory is an explicit startup refusal; a missing
committed Memory declaration remains a separate refusal.

Actual standalone bootstrap driver cases cover no declarations and
only disabled Memory or Channel declarations without mapping libpython
or the physical language image; each opens the real configured socket,
submits an ordinary human input and joins clean exit. Enabled Memory or
Channel declaration, malformed declaration and missing committed
Memory binding refuse before domain startup. All exact runtime/package
locks are released or joined. Coherent native build, installed-plan
regression 14/14 and related actual language-backed Memory lifecycle,
Channel and Telegram integration 55/55 passed. Unsuppressed actual
no-image driver Memcheck passed: zero definite, indirect or possible
loss, zero memory-access errors, 3523 reachable bytes (existing loader
and CCTZ allocations). Strict contract mypy (132), formal inventory and
diff checks passed. No new state topology; production public `run`
and all remaining legacy owner paths are still unadmitted.

### Current completion boundary (source audit)

The original plan remains the acceptance authority; the 18 source probe
findings are construction/call sites, not 18 equally sized modules.
Actual `pal-native --help` still does not advertise production `run`,
and `main.cpp` refuses it instead of selecting a partial graph. The
independent Native graph connects the human model/History/checkpoint,
identity and human control owners and the installed physical Memory and
Channel contributions tested above. It is not the entire production
agent: `dialogue_session.cpp` still constructs the ordinary human
surface with `tool_choice = "none"`, and `dialogue_effects.cpp` requires
that bounded surface. Full model-facing execution, generic extension
publication/retirement, non-image Artifact Exposure and the independent
Bunshin composition are not proven by ordinary-human dogfood. The old
explicit Python runtime and mixed development composition remain in the
checkout. Do not remove source probes or activate `run` merely because
standalone tests pass. The full release gates in section 5 of the plan
remain required, including actual loaded-image and complete behavior
parity, the independently measured whole-runtime memory gate and
exact release artifact provenance.

### Exact switch-advice presentation and full formal inventory run

The native Dialogue owner retains the requested endpoint and thinking
level from the exact assessment request in its detached advice receipt.
The successful receipt's policy pin, catalogue generation/digest and
level are validated even if the fixed prompt cannot fit. Mismatched
assessment evidence returns an explicit control failure rather than
an unavailable-looking confirmation. No setting, permit or provider
submission is created by the display facts. The existing native socket
advice and actual installed Telegram text identify the target while
retaining the same pending confirmation and compaction transactions.
The coherent focused integration subset passed 17/17, plus the direct
C++ controls driver; cases cover direct selection, compact selection,
fixed-prompt refusal without submission, unselected model recovery,
refresh and the actual Telegram `/model`/`think` sequence. The wider
host regression exposed one stale fixture expectation missing the
already mounted cache-policy command; corrected it to the actual
human-only registry (Memory review not mounted in this fixture).
Strict mypy (132) and diff checks passed. No new transition topology.

The complete formal inventory was actually run using the pinned
TLC v1.7.4 jar and `scripts/run_tlc.py` against the current unchanged
formal sources. 173/173 active cases passed (81 positive, 82 expected
counterexamples, 10 witnesses); seven retired entries excluded by
inventory, seven generated topology relations checked. Summary:
`build/native-resident-cutover-direct/full-stage-tlc/summary.json`,
manifest SHA-256
`a9649dcc566019d9503d873fa9b367cb8635774469d05981c22b4aba5650be97`,
base commit 9b6e09e0, dirty tree explicitly reported. This verifies the
formal inventory, not the remaining actual C++/Python composition
and payload invariants. Source gate remained refused at 18 known sites.
No production activation or remote CI.

### Actual native model confirmation on the installed human channel

The human session issues an owning random card and choice token tied
to its exact existing PendingControls/Dialogue assessment permit.
(Only the physical projection receives the opaque token.) A detached
`model_confirmation` interaction has a distinct typed ingress tag and
presentation capability; it is not an ordinary user message, arbitrary
control/action dispatch, or a Memory token. Both the physical queue and
Native adapter require the capability. On the owner lane a selection
must match the exact existing card/token and human scope before it
can enter the existing direct or compact `/confirm` transaction.
Foreign-scope and wrong-token selections are refused without retiring
a different pending permit; stale and repeated choices cannot submit
or change model settings. No new state-machine topology.

Telegram 0.3.8 uses the existing ephemeral physical card owner for
the new explicit projection kind. The actual selected provider renders
target details and one button, retires older same-scope model keyboards
and only publishes mappings after genuine SDK receipts. Text `/confirm`
continues to work; providers without the specific capability and the
local socket keep their existing text/diagnostic behavior. The native
physical image ABI is 17; the legacy Memory queue tuple is unchanged.

Actual installed Telegram private SDK tests cover stale domain draft,
old button, wrong message/thread/actor, exact physical callback and
replay. An independent synthetic physical provider submits the real
opaque card with a wrong Native scope, wrong token, correct selection
and replay, proving the exact native payload guard while preserving the
valid pending selection. Subsequent ordinary generation contains none
of the model confirmation metadata. Physical/provider/Telegram suite
102/102 passed, actual socket/control/compact regression 4/4, legacy
provider/package/architecture regression 50/50; the final Telegram
subset rechecked 16/16. Contract mypy (132), strict physical facade
mypy (5), inventory and diff checks passed. Relevant generated registry,
pending and selection TLC checks (17 reports, including nine expected
mutants) passed with the pinned jar. Final private Telegram wheel
0.3.8 passed the existing provider artifact validator. No real channel
messages, deployment or production activation. Full native composition
and 18 old source sites remain unadmitted.

### Actual installed passive Checklist selection and exact cold reconciliation

Actual installed startup now selects the owning passive module roster
from the same guarded plugin declaration snapshot as the physical
Language plan. The native Checklist owner is present only for the
exact enabled built-in manifest and supported version/dependencies;
an explicitly enabled but missing or incompatible declaration refuses
before domain startup. The core Memory/passive execution clock remain
selected. The actual native host receives this owning roster under the
same root/package lease. Explicit diagnostic graph selection is not
silently substituted, and the fixed legacy comparison graph retains
its established roster contract.

Cold reconciliation computes only the four known passive predecessor
module sets at readable Memory schema fingerprints, then authenticates
the exact source envelope through the existing manifest owner. It
adds only empty passive records, or removes only the exact schema-1
`plan: null` Checklist record. A nonempty or malformed Checklist
being retired refuses and leaves the authenticated checkpoint unchanged;
reenabling the exact installed declaration restores its actual content
and prompt facts. History and existing execution clock data are not
recreated, and cold startup alone does not publish a checkpoint.

The final installed-plan suite passed 19/19, including missing
explicitly enabled declaration, enable/retire across actual Native
restarts, both old empty predecessor rosters, refusal of a saved
nonempty checklist and subsequent exact restore without Python image.
Related actual installed composition, Memory and Telegram suite
42/42 passed before the final missing-declaration guard; independent
legacy-readable schemas and predecessor/checklist regression 30/30
passed. Four unsuppressed Valgrind native lifetimes across actual
selection/retirement passed with zero definite/indirect/possible loss
and zero access errors. Strict contract mypy (132), formal inventory
and diff checks passed. No new state-machine topology. Production
run and generic module/tool publication remain unadmitted (18 old
source construction/effect sites). No deployment or remote CI.

### Installed Cache Reminder configuration declaration

Actual installed Native composition now transfers a single owning
declaration selection containing both the passive checkpoint roster
and the optional Cache Reminder control mount. Only the exact enabled
first-party cache_reminder 1.0.0 declaration with its three required
Core/LLM ports publishes /cache_policy, cache_reminder.inspect and
cache_reminder.configure. A missing or disabled declaration publishes
none of those routes; explicit enablement without the declaration or
incompatible dependencies refuses cold startup. The fixed diagnostic
comparison graph retains the previous settings-only surface.

The existing Native configuration Directory requires the exact selected
route set (both cache routes or neither), including all mandatory domains.
No separate lifecycle transition authority was added. Offline settings
are preserved even when the optional plugin is disabled; a failed live
configuration request cannot instead write directly to SQLite. The
actual enabled composition still explicitly reports timer_owner:
not_mounted and activation: on_start. This is configuration publication,
not the remaining reminder/keep-alive scheduling and card lifecycle.

Focused installed, cache configuration and configuration CLI pytest
57/57; previous common socket/deployment regression 3/3; actual
exception-disabled configuration Directory driver 1/1. The three actual
cold cache selection/refusal tests were rerun under unsuppressed
Valgrind (five processes: absent, enabled, disabled and two startup
refusals), all zero definite/indirect/possible loss, zero errors, only
three standard descriptors at exit. A first Memcheck fixture used a
Unix socket path longer than the address limit; rerun under a short
private filesystem path. Logs:
build/native-resident-cutover-direct/cache-control-installed-memcheck.
Generated Jacquard port and module roster relations and ten actual TLC
reports (four positive, six expected mutant counterexamples) passed.
Strict mypy (132), inventory and diff checks passed. No production
activation, remote CI, real provider request, or change to the original
full release acceptance boundary.

### Actual Model owner computes immutable estimated reminder deadlines

The coherent cache configuration ModelControl receipt now carries the
typed deadline outcome of the same FF-owned settings and observer
sample. The native deadline contains the exact catalogue generation,
scope, binding, epoch and endpoint, and absolute monotonic notice and
expiry instants; later receipt delivery cannot renew the anchor.
Disabled/absent, expired, insufficient context and invalid evidence
have typed refusals. The policy compares arbitrary-width validated
decimal settings without truncation, and a due callback's revalidation
requires the exact observed key and mode within the original expiry.
The existing legacy estimated policy admits a minimum whole second
at scheduling, while a due re-observation allows a positive fractional
second. Keep-alive mode is recorded, never granted economic authority
by this estimated observer. No new state-machine topology.

Model host SONAME 158; the actual standalone native host, resident
bootstrap, native executable and focused drivers were rebuilt
coherently. The actual Native async control receipt was checked after
a joined ordinary generation, on disable/enable without extending the
absolute lifetime, after a side question, after a new context record
below the minimum and on a failed generation. The direct independent
deadline driver compiled without exceptions and passed. Fourteen
estimated schedule cases were compared against the pinned legacy
Python manager's real two timer offers; 26 Python oracle/domain tests
passed. Actual Model host, installed graph, deadline and cache
configuration regression 36/36; retained human host/socket config
6/6; direct deadline CTest 1/1. Unsuppressed actual Model host
Valgrind: zero definite/indirect/possible loss and zero access errors
(build/native-resident-cutover-direct/cache-deadline-model-memcheck.log).
Strict mypy (132), formal inventory and diff checks passed.
No production activation or external provider request. The actual
deadline scheduling, physical reminder card/receipt/withdrawal and
keep-alive lifecycle remain open; the existing public activation
still honestly reports timer_owner not_mounted.

### Native cache notice receipt and retirement lifetime

The generated CacheNoticePhase owner separates two accepted deadline
receipts, one physical publication receipt, one exact human claim and
the physical withdrawal receipt. Timer identities cannot be replayed;
busy retry is bounded by five seconds and the original monotonic
expiry. Retirement invalidates the claim immediately without dropping
accepted timer/physical obligations. A late successful delivery or an
uncertain physical publication must lead to withdrawal, never reopen a
visible claim. A confirmed-absent publication can retire without
withdrawal; a failed withdrawal retains its unconfirmed fact. The
unique non-movable owner refuses foreign-thread use and joins only
when the generated terminal and all exact accepted receipts agree.

The exception-disabled lifetime regression passes actual resident FF
timer admission/due/cancellation with a synthetic late physical
receipt, plus exact retry, wrong timer/ticket, scope and notice,
cache-generation replacement, delayed expiry and uncertain withdrawal
cases. This is not yet a live provider card or installed timer
composition. Focused CTest 3/3 (lifetime, deadline policy, resident);
unsuppressed Memcheck of the actual FF/lifetime fixture: zero
definite/indirect/possible loss, zero errors, three standard descriptors
only. Generated relation conformance and actual TLC: 2 positive models,
4 expected mutant counterexamples (late delivery reopening, claim
reopening, premature join and retaining a joined delivery).
Reproduction: experiments/native_core/spec/check_cache_notice.py;
reports build/native-resident-cutover-direct/cache-notice-tlc.
Strict mypy (132), formal inventory and diff checks pass. The
remaining concrete step is to connect this owner to the actual
installed Reminder's turn/activity observations and fixed physical
notice/withdrawal port; keep-alive still requires its separate model
economic owner. No production activation or real external delivery.

### Actual physical cache notice port and installed Telegram 0.3.9

The native physical image ABI is 18. Cache notice show/withdraw is a
separate fixed typed Portal operation, with its own negotiated
capability and human selection tag. The native transport and language
queue retain the exact selected provider route/handle after terminal
reply; a newer human input cannot redirect either the old withdrawal
or a stale queued show. The accepted physical receipt is one logical
operation, not a fabricated byte count or model/turn receipt.
Confirmed absence before render requires no provider effect; uncertain
publication retains the physical withdrawal obligation. The
DialogueTextEffects sink admits fixed shows only idle, and physical
withdrawal remains possible during another turn. No arbitrary send
or business dispatch surface was added.

Telegram 0.3.9 presents one estimated reminder with three opaque
buttons, no cache epoch or action arguments. It retains the exact
SDK message identity, scope and publication proof. Unknown SDK
submission publishes no usable button, and withdrawal of an unknown
effect remains a failure rather than claiming absence. The actual
physical provider can revoke the exact old keyboard after newer
route observation. No real messages were sent. The selected native
business reminder is not yet mounted: cache-specific ingress refuses
explicitly rather than becoming a Memory or model control.

Actual C++/CPython Portal queue driver and SDK test fixtures verify
the exact selected/retained route, old show/foreign withdrawal refusal,
duplicate identity refusal, joined show and withdrawal, and stale or
uncertain effects. Final physical/Telegram/installed cache subset
43/43 passed; wider Python channel and installed graph 87/87 passed
before the final command catalogue correction. The wider Telegram
dogfood caught an earlier optional-command bug: /control still
compared to the unconditional table after cache_policy was removed.
The catalogue now consumes the same filtered declarations as the
actual native registration and checks every row. Both actual model
controls and model-card confirmation pass again; the installed cache
selection test also checks /control with and without the declaration.

Focused Native CTest (lifetime, deadline, resident) 3/3, generated
CacheNotice relation and TLC 6/6 (2 positive, 4 expected mutants),
formal inventory and strict 132-file contract mypy passed; strict
three-file Python physical facade mypy passed. Full provider strict
mypy is not clean in existing Telegram SDK typing/legacy endpoint
code. The private Telegram wheel 0.3.9 passed the real provider
artifact validator. Actual physical C++/Python fixture Memcheck
reports 240 definite bytes, 1696 possible bytes and eight contexts;
an import-only same-interpreter baseline reports exactly those
same eight third-party pydantic_core/rpds loss records and sizes.
No additional native or physical-queue loss or access-error context
was observed; both retain only three standard descriptors. The
unsuppressed logs are retained under
build/native-resident-cutover-direct/cache-notice-physical-{memcheck,import-baseline}.log.
This is not a clean whole-process Valgrind gate. Actual installed
timer scheduling, human domain claims and economic keep-alive
remain open. No deployment or production activation.

### Actual installed estimated Cache Reminder business owner

The selected first-party declaration now mounts the estimated reminder
owner in the real Native common resident. Ordinary human completion
with a saved checkpoint retains an exact capable physical route; the
Native owner observes the coherent Model settings/deadline only when
idle and schedules both exact deadlines through the Resident FF timer
owner. Pending human ingress wins over a new observation. Due
notifications transfer receipts on the owner lane; the owner pump
re-observes the exact anchor before publication. The existing generated
CacheNotice lifetime remains the sole notice-transition authority;
timer identities, query revision and physical receipt obligations
are explicit payload guards. Busy retry uses the original expiry.

User activity retires the generation. A matching scoped opaque human
selection consumes one permit and reaches dismiss, typed persisted
disable or the ordinary human manual Compact transaction; no timer
can itself submit a model request. Policy/enablement changes
re-evaluate the selected route while lead/minimum-only changes
preserve the existing deadline and are checked at due time. Shutdown
joins outstanding Model observation, FF timers and physical withdrawal
before releasing the sink. A lost Portal admission is distinct from
proved-absent, and an unknown physical show/withdraw marks the
actual close unresolved. The installed human configuration
presentation reports estimated_reminder/live for this mode.
The fixed comparison graph is unchanged and paid keep-alive remains
explicitly not mounted; the estimated owner makes no fallback
economic decision.

Actual installed private Telegram SDK dogfood covers dismiss and
new activity invalidation, durable disable, expiry, exact human
Compact, shutdown with a visible card, shutdown before the
physical show receipt, and unknown physical delivery with explicit
nonclean shutdown. All seven passed on the final artifact. The
fixture caught a keyword-only SDK constructor issue and corrected
the cache-card projection; successful compact now has a natural
human text while preserving the exact socket diagnostic. Wider
physical, Telegram and installed graph regression 134/134 before
the final typed admission tightening; focused recheck 27/27,
then final seven installed owner cases. Direct exception-disabled
owner harness tests partial paired timer admission, stale queries,
user-priority invalidation, unconfirmed admission, keep-alive
nonadmission, settings rearm and genuine retry. Final focused CTest
4/4. Generated CacheNotice/TimerTransfer relation conformance and
actual TLC 14/14 (four positive, ten expected mutants). Strict
132-file contract mypy, formal inventory and diff checks passed.

Final pure C++ owner Valgrind is clean: all heap blocks freed,
zero errors, only standard descriptors. Actual installed early-stop
Telegram run under unsuppressed Valgrind also passed functionally:
240 definite and 1584 possible bytes from pydantic_core/rpds,
zero invalid access contexts; the independent ordinary installed
Telegram baseline has 240 definite and 1664 possible bytes from the
same dependencies. This remains a third-party whole-process memory
gate, not a claim of zero total Python leaks. Logs in
build/native-resident-cutover-direct/cache-reminder-mounted-*.log
and cache-reminder-owner-final-memcheck.log. Final private
Telegram 0.3.9 wheel passed the real provider artifact validator.
No deployment, external provider request, or real Telegram send.
Production source gate still refuses 18 old construction/effect
sites; economic keep-alive and original full release gates remain.

### Model SO owns paid carrier capability

The actual cold assembly descriptor now publishes a typed
`paid_carrier_capture` capability together with the corresponding
private shape options. It is incorporated into the exact compiled
configuration digest and committed catalogue declaration; the Native
Model owner's ordinary observation source reads it only from that
catalogue binding. It is not inferred by Resident from provider, shape,
model ID, arbitrary request metadata, or the user's current reminder
setting. An implicit, hybrid or disabled declaration cannot claim this
explicit-cache capability. Existing legacy catalogue adapters default
to false. The flag grants neither a physical carrier nor an economic
action: actual accepted prepared TTLs, final usage, exact physical
join, and current retained-carrier evidence are still needed.

Model image ABI 100 and ModelHost SONAME 159 were rebuilt with the
actual checked Release/no-exceptions configuration, including the
standalone resident and default model images. The real host loads the
model assembly and probes eight cold cases: admitted Responses and
Anthropic explicit configurations, unavailable credential authority,
implicit/hybrid/disabled mode, foreign URL, and an unpriced Anthropic
model. The bound catalogue driver checks contradictory declarations,
unpublished and replaced generations, and the exact source capability.
The endpoint inventory against the pinned independent legacy checkout,
persisted catalogue publication, actual image capability and ordinary
join observation tests passed 4/4; native catalogue CTest 1/1.
Unsuppressed actual image/host Memcheck found zero definite, indirect
or possible loss and zero access errors, with 328 bytes still reachable
in two root-registry allocations. No state-machine topology changed.
Production `run` remains refused (18 old call/construction sites).
No request was submitted to an external provider and no paid keep-alive
was scheduled. The next paid-cache obligation is retaining the exact
ordinary physical join and proving the Book's capture inputs.

### Ordinary Model join retains a paid cache account

The common DialogueOwner passes the real ordinary turn identity (not
request Metadata) and an explicit, non-cancelled join disposition into
the Model lane. The selected catalogue capability is the only source
that can request a paid physical carrier. Side questions, semantic
Compact and transient ordinary work cannot request a new carrier. A
new ordinary opening first clears the old account and joins its
physical retirement, then transfers the new opening and its human
accounting evidence. The large retirement continuation has one unique
owner rather than increasing the capacity of all inline invocation
slots.

A successful submitted terminal response must provide final,
non-anomalous reported input/cache-read/cache-write/output counters
with an exact nonnegative partition. After successful physical join
and ordinary usage ledger settlement, the native Model owner accepts
the actual current offered token, resolves the bound image's economic
terms for the actually prepared TTLs, clamps the lifetime, and links
the existing Jacquard Book to that exact token. A refused or
economically inactive account does not retain the offer. Observer-only
cache lifetime receipts still discard paid data: the private bound
descriptor cache now preserves the full descriptor for the Model
owner's separately proven capture gate. No new provider submission
path or background timer is introduced.

Actual checked Release/no-exceptions ModelHost SONAME 160 and
standalone common Resident were rebuilt. The independent actual Model
Host test uses Responses shape, a dedicated synthetic paid economics
assembly, and a private loopback provider; the production URL/price
admission was not relaxed. It proves retained capture, isolated side
reply, replacement retirement, missing usage, non-retaining join and
a failed ordinary request, with exactly six explicit requests and no
renewal. The test exposed and corrected the observer-only descriptor
projection that previously erased paid terms even on the owner lane.
Focused endpoint/legacy inventory, ordinary generation and seven
actual installed Telegram reminder-owner cases passed 12/12, native
catalogue CTest 1/1 (including incomplete and contradictory usage
guards). Generated HostStream and KeepaliveAccount relations matched
Jacquard; actual TLC 5/5 positive models (including host carrier
safety) passed. No state-machine relation changed.

Unsuppressed Valgrind on the six-request physical paid-carrier
fixture reported zero definite/indirect/possible loss and zero errors;
four still-reachable allocations totaling 528 bytes are retained
in the log (build/native-resident-cutover-direct/paid-human-join-memcheck.log).
The separate Anthropic ordinary paid-join behavior has not yet been
verified. No automated paid Keep-alive scheduling or production
activation; source gate still refuses the 18 original construction/
effect sites. The full release gate remains open.

### Distinct turn-plan settlement and paid-carrier retention

The model SO now declares a separate typed `cache_turn_plan`
capability. An explicit Anthropic economic plan requires its per-turn
settlement even when the selected model has no supported paid price or
the provider did not supply complete paid usage. Responses only
declares this stateful plan when its actual retained-carrier strategy
requires it. The cold descriptor and committed catalogue reject an
implicit/disabled/hybrid stateful plan or a paid carrier declaration
without the plan capability; the digest binds both declarations.
Model image ABI 101 and ModelHost SONAME 161 identify the new contract.

The common ordinary Human Model path supplies the actual turn ID to
the selected plan. A successful ordinary physical response can accept
the shape plan without granting paid carrier authority. After physical
join the exact bound shape retires its own turn scope; the host's
closed-turn guard refuses subsequent admission of that identity.
This is distinct from retirement of the retained carrier: the latter
can survive a successful turn-scope retirement. A typed retirement
receipt precedes the usage ledger/paid account capture. A refused
retirement cannot retain a paid account and emits an explicit
diagnostic. Opening refusal before a physical stream is published
still uses the shape's existing attempt rollback and bounded scope
eviction; explicit join-time retirement is not a claim of a new
opening-failure cleanup protocol.

The actual independent Model Host fixture now exercises both
Responses and Anthropic shape images with a dedicated local synthetic
economic assembly, plus an unpriced Anthropic plan. Each case checks
six explicit loopback human requests, retirement scope counts,
reused-turn refusal without submission, isolation, replacement,
missing usage, non-retaining join and a provider failure. The
unpriced fixture accepts the shape plan without retaining any paid
account. No production URL/price admission changed and no autonomous
renewal is enabled.

Checked Release/no-exceptions standalone resident and model images
rebuilt. Actual model/legacy endpoint and ordinary join tests 7/7,
installed Telegram reminder-owner regression 7/7, native catalogue
CTest 1/1. Actual Anthropic projection/keepalive wire and economic
tests 34 passed, four legacy mixed live-bridge cases skipped because
PAL_NATIVE_LIVE_DIR was not supplied (not counted as passes). These
exercise the actual shape with the existing Python codec oracle,
including the carrier's survival of turn retirement; the paid Human
fixture proves the independent Model owner's join and ledger path.
Generated AnthropicCachePhase matches Jacquard and four actual
Anthropic phase/ledger/retirement/carrier TLC checks passed.
No state-machine topology changed. Unsuppressed Memcheck on all
three actual human carrier fixtures: zero definite, indirect and
possible loss, zero errors; 528 still-reachable bytes per fixture.
Logs under build/native-resident-cutover-direct/cache-turn-plan-*.
Source gate remains refused (18 construction/effect sites). No
production activation.

### Actual Model settings receipt includes the economic deadline

The native paid carrier now retains its exact committed catalogue
binding and actual ordinary turn identity, captured only after the
physical join, scoped-plan retirement and economic Book acceptance.
Legacy raw captures cannot synthesize this native identity. The
coherent Model cache configuration receipt now includes a separate
typed paid deadline (or explicit refusal) when keep-alive is selected.
The Model lane rechecks the current committed catalogue, matching
estimated epoch, exact account and live physical carrier, and the
actual Book decision. Both estimated context and paid target must
satisfy the configured minimum. The timer lead is capped at the
integer fifth of the paid TTL, and its expiry is the real Book
expiry, not the time at which a settings or timer receipt arrives.
In-flight/claimed/stopped, absent, disabled, stale and expired accounts
cannot produce an actionable plan. This is detached timing evidence,
not a provider submission permit.

The actual checked Release/no-exceptions ModelHost SONAME 162 and
standalone resident were rebuilt. Three actual independent model
carrier fixtures test mode activation, exact catalogue/epoch/turn/
account/token, replacement, disable/re-enable without extending expiry,
and absent unpriced/incomplete-usage accounts. The two deadline
oracles independently execute the pinned Python legacy manager for
14 estimated and 14 paid timing cases. Native no-exceptions driver
also checks delayed observation, expired and in-flight accounts,
compact before confirmed renewal, and zero-lead refusal. Focused
deadline/ordinary/installed Telegram regressions passed 13/13;
native deadline CTest 1/1. All three actual carrier fixtures under
unsuppressed Valgrind: zero definite/indirect/possible loss and zero
errors, 528 still-reachable bytes each. No state-machine topology
changed. Source gate still refuses 18 old construction/effect sites.

This completes the coherent paid timer observation, not the scheduler
or paid heartbeat transaction: the next step must revalidate the exact
deadline on the Model lane, admit one economic action, join physical
submission/usage and retire or renew the same anchor before rearming.
Confirmed economic renewal must also refresh the observer's epoch
lifetime, and any fallback card must explicitly distinguish the reason.
No external provider request, background paid schedule, or activation.

### One native paid heartbeat transaction

A dedicated typed ModelAsync operation now accepts only a detached
paid deadline key and its exact expiry. It re-observes persisted
settings, the current bound model/turn/account/carrier, the actual
Book decision and due time. An early, duplicate, foreign, stopped
or replaced observation cannot begin a payment. One admitted
Book action owns a single native asynchronous continuation through
the existing retained-shape heartbeat, physical observation and
join. The first physical pull rechecks paid policy and current
carrier; there is no generation compiler, retry, tool or history
effect on this path.

The owner folds detached HTTP/usage/provider evidence and the
existing reasoning-removal proof, preserves submission extent, and
settles the existing generated economic Book only after closing
the physical stream. The separate native usage bucket records
one attempt, including conservative estimated cost when final
usage is missing or uncertain. Confirmed renewal refreshes the
same reminder epoch using the actual request start time. Invalid
usage, failed or stale settlement and uncertain cleanup receive
typed evidence; inactive carriers are physically released.
Cancellation is a separately acknowledged intent, stops at the next
owned observation boundary, and cannot grant renewal credit. The
physical operation remains owned until join rather than treating
the cancellation acknowledgment as completion. Host synchronous
shutdown refuses an active transaction; final destructor drain
waits for it before closing lower owners. No new handwritten
transition relation: the existing Jacquard economic Book and
HostStream own the action/physical phases.

Checked Release/no-exceptions ModelHost SONAME 163 and standalone
resident rebuilt. Six due-time native ModelHost fixtures use short
synthetic economics and actual private loopback Responses/Anthropic
shapes: successful renewal and exact cost on both, missing usage,
provider failure, cancellation and abandoned host drain. They
assert foreign and early refusal, no duplicate submission or
in-flight duplicate, actual usage ledger separation, exact expiry
renewal, and joined retirement. No production provider policy was
relaxed. Final six fixtures passed, the prior deadline/ordinary/
installed Telegram regression 13/13, native deadline/Book/catalogue
CTest 3/3. Generated HostStream and KeepaliveAccount relations
match Jacquard; actual TLC eight checks (five positive and three
expected mutants). Unsuppressed Valgrind on actual successful
renewal and abandoned drain: zero definite/indirect/possible loss,
zero errors, 528 still-reachable bytes each. The drain fixture
explicitly reports its abandoned consumer receipt after producer join.
No automatic Resident scheduling, hot compact, external provider
request or production activation. The production source gate
still refuses 18 old construction/effect sites.

### Native estimated fallback for explicitly ineligible paid anchors

The existing resident notice owner now admits an estimated human
reminder in keep-alive mode only when the coherent Model observation
explicitly reports an absent, stale, expired or insufficient-context
paid anchor. The card identifies the fallback reason. Missing paid
evidence, unavailable/invalid observations, actionable paid deadlines
and ambiguous no-action (including in-flight) receipts do not admit
this fallback. The due-time observation must still admit the same
policy and exact estimate identity, otherwise the timers retire
without physical presentation. There is no paid submission on this
route. The existing generated CacheNoticePhase owns its unchanged
lifetime and receipt topology.

Rebuilt the checked Release standalone resident and focused owner
driver. Owner CTest 1/1; eight actual installed Telegram reminder
cases and two independent deadline oracles 10/10, including two
successive fallback cards and exact withdrawal on the unpriced
loopback endpoint. The fixture verifies the physical fallback reason
and counts only ordinary provider requests. Paid heartbeat scheduling
and hot Compact remain unmounted; the keep-alive paid timer status
continues to report not_mounted. No production activation.

### Paid deadline lifecycle and exact cancellation custody

Defined and generated the native CachePaidDeadlinePhase relation.
Its separate bounded obligation model tracks the timer, single
admitted economic action, independent cancellation receipt and
retirement. The scheduler accepts only a typed immutable exact
heartbeat deadline, never a model body. Receipts are transferred
back to the owner pump; input demand retires before admission,
busy admission retries only before the original expiry, and an
acknowledged cancel intent cannot substitute for the action join.
An already admitted cancel receipt remains owned even when the
physical action finishes first. No new generation can be opened
until the existing entry joins. Missing action receipt or cleanup
failure explicitly marks the owner unclean. The Model transaction
remains authoritative for due identity and economic acceptance.

No-exceptions driver covers successful join, demand before start,
busy cancel admission, both action/intent completion orders, busy
start and timer retirement, unknown receipt, and refused timer.
Three focused native owner/lifetime CTests passed. Generated relation
conformance and actual TLC phase and safety checks passed; three
mutants correctly fail retirement coherence, join-before-cancel,
and discard-action-on-cancel obligations. Unsuppressed Memcheck
on the new driver: 0 bytes in use at exit, 0 errors. The new
lifecycle owns no real provider request in its independent driver;
the actual fixed Model transaction and FF resident timer ports
must next be composed on the real resident loop. Release source
gate remains refused; no activation.

### Actual Resident paid heartbeat schedule, cancellation and usage

The installed Cache Reminder owner now takes the exact saved ordinary
turn identity from the physical Channel settlement. An actionable
paid deadline must match that turn and the same estimated catalogue,
binding and epoch. The existing FF timer port drives the generated
paid lifecycle. Model heartbeat admission uses the already generated
Dialogue Control relation, not a user slash, generic model prompt or
new execution path. Exact cancellation intent has its own model-lane
ticket and libuv receipt watch. The ordinary admission loop prioritizes
buffered human/configuration demand before the paid timer and retains
an in-flight action until the actual action and cancellation receipts
join. Shutdown also retains that custody. Confirmed renewal verifies
account identity, accounting receipt, renewals and expiry before
requesting a fresh coherent observation. No automatic re-send after
unconfirmed submission; actual hot Compact is explicitly unmounted.

ModelHost SONAME 164 carries the exact committed usage snapshot after
the paid accounting attempt, so the Resident's existing revision
observer sees paid costs and attempts without a synchronous Model
call. The status JSON and human presentation distinguish the paid
bucket from the human submission bucket. On a selected graph the
configuration status honestly reports partial activation and
paid_heartbeat timer owner, not full economic keep-alive parity.

Checked Release/no-exceptions rebuilt, actual pal-native linkage
resolves SONAME 164. Two actual installed Telegram private-loopback
Responses cases use a separate explicitly selected test-only assembly,
never a production policy relaxation: two successive timer-driven
renewals with real /status reporting two paid successes; and an
in-flight privately held heartbeat, followed by human /status which
waits for cancellation and reports one failed paid attempt. Both
assert exactly the expected number of provider requests, no tools
and no heartbeat output to the human. Eight installed reminder
scenarios, six ModelHost transaction fixtures and two legacy deadline
oracles also passed (18/18). The installed pure-Native cache policy
selection test initially used the stale 163-linked bootstrap driver
and refused its images; after rebuilding the actual driver, it passed
1/1. Focused native CTest 4/4. Actual common human-control TLC check:
5 positive models and 20 expected mutant failures. Generated paid
deadline relation and separate safety model were already verified at
4d363465, unchanged here.

Unsuppressed ModelHost success and cancel fixtures under Memcheck:
2/2, zero definite/indirect/possible loss and zero memory-access
errors, 528 still-reachable bytes in each. Actual installed Telegram
cancel case also passed under Valgrind using a short private runtime
path; the first attempt's long path exceeded Unix socket startup
limits. Final full process retains 240 definite bytes (pydantic_core),
1584 possible bytes (pydantic_core/rpds), zero indirect bytes and six
loss contexts, no invalid memory-access context. These allocations
are within the independently recorded physical import baseline
(240/1696 bytes, eight contexts), not a clean whole-process gate.
Unsuppressed final log: build/native-resident-cutover-direct/
paid-installed-memcheck-cancel.log. No external provider request or
production activation. Post-failed-renewal fallback and paid hot
Compact remain open; source release gate remains refused.

### Exact post-heartbeat failure reminder

The actual Resident cache owner distinguishes failure of one joined
paid heartbeat from a general no-eligible-anchor observation. Only
the exact stopped Book account, joined physical/carrier cleanup and
accepted accounting receipt may create the failed-renewal notice
candidate. The candidate carries the old epoch/binding/catalogue and
immutable paid expiry. A fresh Model observation must still confirm
that same eligible estimate and an explicitly ineligible paid anchor;
the notice is capped by both expiries. A new eligible payment, stale
epoch, unavailable observation, user activity or policy retirement
does not retain it. The normal due-time notice proof rechecks those
facts before a physical real card. Reasoning removal has its own
fixed human-facing explanation. No new payment or replay is
authorized by this failure path.

Checked Release resident and owner driver rebuilt. Two actual
installed Telegram/loopback Responses cases remove final usage or
report reasoning removal from the paid response. Each produces
exactly one appropriately explained human reminder, joins its
dismiss/withdrawal and makes exactly two provider requests (one
ordinary and one heartbeat); no heartbeat text reaches the user.
The eight prior installed reminder cases and two independent legacy
deadline oracle cases passed as well (12/12). Owner driver adds
exact-reason/expiry, replacement, activity and unexpected active
account cases; owner/lifetime CTest 3/3, actual driver unsuppressed
Memcheck 0 bytes in use and zero errors. No state topology changed;
existing verified notice and paid-deadline relations are reused.
Automatic hot Compact is still outstanding; no deployment.

### Read-only paid hot Compact preparation and exact deadline identity

The semantic Compact preparation now accepts a distinct typed
PaidHotCompact key and immutable expiry. It is available only for
the already committed resident catalogue, the same observed paid
account/physical carrier, at the actual due time, with confirmed
previous renewal and an economic decision of Compact. Missing,
foreign, early, expired and policy-disabled observations receive
typed refusal. The hot-only semantic route must use the resident
scope and fixed tool-free Compact projection, with no provider count,
opaque/handoff mixing or active tail. Cold semantic Compact retains
its separate compact scope. The measured seed must carry exactly the
same deadline identity and is not a claim. The actual generation
entry explicitly refuses a hot seed until its submission transaction
is mounted. No provider request is made by this preflight.

ModelHost SONAME 165; the synchronous legacy reply pool is sized from
the actual measured catalogue receipt (2056 bytes rather than the
old 2048-byte bound), still a fixed bounded inline pool. Native
asynchronous consumers do not enter that pool. Checked Release
ModelHost, actual standalone resident and Dialogue driver rebuilt.
The private actual Responses fixture uses shorter synthetic economic
terms to produce a true Compact decision after one renewal. It
verifies foreign, early, nonsemantic, provider-count, disabled and
expired refusals, exact due preparation, unchanged unclaimed Book
and explicit proof of no hot submission. The two provider requests
are ordinary and heartbeat only. Both normal semantic Compact owner
fixtures (with and without passive modules) and two independent
deadline oracles passed (5/5). Actual new preflight fixture under
Memcheck: zero definite/indirect/possible loss, zero errors, 528
still-reachable bytes.

The next submission transaction has a separate composed obligation
model PaidHotCompactClaimSafety, instantiating the *existing*
generated Book and HostStream relations. Current generator
conformance passed; TLC 3 positive checks and 3 expected mutants
(claim without preflight, submit expired, release before join).
This is a contract for the pending claim/proof/first-pull path,
not evidence that that path has been implemented. No new runtime
state machine topology. Actual hot Compact submission and Resident
scheduler composition remain open. No production activation.

Additional checked-165 focused regression: actual Responses and
Anthropic heartbeat renewals and installed Telegram failed-renewal
reminder passed 3/3. Total focused evidence for this change 8/8.

### Actual Model hot semantic Compact claim, proof and first pull

The bound human-semantic Model operation now rechecks the measured
paid deadline and the exact current catalogue before opening. Only
that fixed tool-free semantic route can consume the paid capability;
the raw retained, provider auxiliary/count and opaque program routes
cannot use its measured hot seed. It reserves one generated host
stream before claiming the existing generated economic Book, then
transfers the exact retained physical carrier to the selected Shape's
existing compact marker/prefix proof. No send is admitted from
opening alone.

The Model owns the one claimed stream until the actual first pull or
physical retirement. First-pull authorization rechecks the exact
current account/epoch/binding/catalogue, current persisted mode and
minimum context, and original expiry, and consumes the Book exactly
once before crossing the lower pull boundary. Cancellation intent
before pull invalidates the Book but does not release stream custody.
A missing/stale/expired/disabled claim produces a typed not-submitted
failure; no cold Compact or retry. Shape proof failure joins the
actual retained-carrier release before returning. Close joins the
actual stream and retires any still-owned claim; unresolved cleanup
cannot be reported as healthy shutdown. Successful hot compaction
uses the separate existing human semantic accounting path, retires
its exact Shape turn plan and does not capture a new paid carrier.

Checked Release/no-exceptions ModelHost SONAME 165 rebuilt, no
public ABI layout change since the preflight. Actual private
loopback Responses and Anthropic fixtures both submit one hot
semantic request only after ordinary generation and a confirmed
heartbeat, and both reject a changed marked prefix without a third
provider request. Five actual Responses guard fixtures prove changed
prefix, expiry between prepare and pull, disable between prepare and
pull, cancellation before pull and close before pull. Duplicate
admission is refused while the stream is in custody. Those eight
focused cases passed (including both positive Shapes). The final
additional preflight, abandoned prepared-stream drain, ordinary
semantic Compact and installed paid heartbeat regression passed
4/4. Actual hot submission and abandoned prepared-stream drain
Memcheck 2/2: zero definite/indirect/possible loss and zero
memory-access errors; 528 still-reachable bytes per case.

Generated Book and HostStream relation conformance and actual TLC
3 positive models plus 4 expected mutants (now including cancelled
claim submission) passed. The paid semantic Compact scheduler,
fresh Identity/History capture and actual resident publication
are still unmounted. Source gate remains refused (18 actual old
construction/effect sites); no production activation.

Final explicit nonsemantic route guards were rebuilt after the
preceding suite; actual bound hot submit, read-only/opaque-bypass
refusal and ordinary semantic compact 3/3 passed on that image.

### Actual hot semantic Compact on the Native Dialogue owner

The idle Dialogue/History owner now admits the measured exact paid
Compact deadline and binds it to the last turn of the captured sealed
history. The hot route is always semantic, uses the retained resident
scope, and cannot enter the active-tail or handoff route. The next
Identity preamble is prepared separately and never sent as the old
prefix. The actual Shape proof exposed a discrepancy not exercised
by the earlier direct ModelHost fixture: ordinary History projection
assigned settled-history regions to closed ranges, but the detached
Compact source retained their original region tags and consequently
lost the old marker. Hot projection now overlays the fixed-preamble
and settled-history regions on immutable range pins; it does not
rewrite archival data, copy semantic bodies, change the cached bytes,
or relax the Shape proof. Responses gives a distinct diagnostic for
missing marker, invalid evidence and a changed fingerprint.

An exact-key cancellation is admitted only before archive admission,
with the existing generated DialoguePhase controlling custody.
Cancellation after opening suppresses the first pull; cancellation
after submission retains physical join and accounting but refuses
candidate installation. Cache-turn retirement must be positively
acknowledged. Once archival installation is admitted, cancellation
is too late and the real durable commit result remains authoritative.

Checked Release/no-exceptions build of the actual resident, Dialogue
driver and private paid assembly passed. Actual loopback Responses
Dialogue fixtures 4/4 on the final test roster: success, cancellation
at opening (two provider requests only), cancellation at joining
(three requests, no durable Compact), and too-late cancellation.
Cold recovery verifies the exact old or new checkpoint sequence;
successful install also verifies the next request uses the updated
preamble and compact summary. The fixture must declare its actual
Responses replay identity for an un-compacted checkpoint restore.
Six prior ordinary Compact and direct Responses/Anthropic hot
submission/prefix mismatch regressions passed. Success Memcheck:
zero definite, indirect or possible loss and zero errors (3,538
still-reachable bytes). Generated DialoguePhase conformance plus
TLC two positive models and four expected safety mutants passed.
Automatic resident schedule and physical result notice are still
unmounted; no production activation or weakening of the 18-site
source gate.

### Fixed resident hot Compact intent and physical Identity continuation

The human session now exposes a separate typed paid-hot-Compact
entry (not a manufactured slash command). It requires the exact
resident catalogue/scope, configured cache control and no outstanding
human confirmation. It uses the same generated HumanSession and
HumanResidentControl Profile -> Compact -> Rebind continuation as
manual Compact. The next profile read supplies immutable next-epoch
authors from the actual Identity owner. A matching cancellation on
the profile continuation is latched as a payload guard; the admitted
read must physically join before returning a not-submitted cancelled
report. Foreign deadlines cannot cancel it. Physical read failure is
still reported as failure rather than hidden as a cancelled success.
Once Compact is admitted, the effects port forwards the exact permit
to the Dialogue owner, not a generic cancellation or stop operation.

Checked Release/no-exceptions resident and Dialogue driver built.
All four actual paid Dialogue fixtures now also exercise the
persisted asynchronous Identity read: wrong catalogue refusal,
recursive admission refusal, wrong-permit cancellation refusal,
exact cancellation before Compact admission (no provider request),
and a fresh read producing the exact typed Compact work and next
authors. Four hot cases and two existing human-session/host fixtures
passed 6/6. Actual generation conformance for both DialoguePhase and
HumanResidentControlPhase and TLC four positive checks plus seven
expected mutants (including cancelled profile admission, admission
before read join, release before read join) passed. No new handwritten
state transition authority.

The exact timer -> fixed resident operation -> physical result/Memory
proposal delivery connection remains unmounted; this change only
establishes and tests the resident control continuation and cancellation
boundary. No production activation; the 18-site source gate remains.

### Actual Resident paid hot Compact and exact physical result publication

The paid timer owner now launches the existing fixed typed hot Compact
transaction (no synthetic slash or tool call), preserving the established
generated deadline phase and FF timer ownership. The Common Resident
retains the exact permit across Profile, Compact, and recipe publication;
its cancellation matches that permit, and a late cancellation never
removes a pending physical result or a durable commit. Usage-accounting
and recipe-publication failures are separate from the actual installed
checkpoint. No provider retry or cold semantic fallback is admitted.

The Cache Reminder owner retains the original settled human route
independently of subsequent human demand. A joined Compact can publish
one fixed detached result, and the owner remains observing/draining
until its actual physical receipt. The result path has no new reply
handle, generic send or model/tool surface. Only a successfully
installed proposal is passed to the existing Memory Review owner. The
returned batch identity (not the input Compact source reference) is
authoritative; after staging and actual physical card publication, the
local adapter publishes that exact review binding for human decisions.
Stage or physical failures are unconfirmed, not silently retried.
A stale or duplicate physical result is refused at both the Native and
Python queue boundaries. Physical language ABI 19; Telegram 0.3.10
explicitly opts in to the new fixed result capability. A provider
advertising only the old reminder capability cannot launch hot Compact
on its route. Keep-alive mode presentation now identifies the mounted
paid heartbeat and Compact timer owner.

Checked Release/no-exceptions actual resident, configured native
bootstrap driver, Dialogue/physical driver, and both deadline-owner
drivers rebuilt. Four actual installed Telegram private-loopback cases
passed on the final native guard build: automatic success and next
generation with the summary, invalid candidate and old-history
preservation, user demand cancellation during submission and next normal
generation, and committed Memory candidate with actual native card
selection updating the durable review decision. The last fixture proved
the actual selected Memory provider and original Telegram route. Old
paid heartbeat and unconfirmed-renewal reminder, manual reminder
Compact, installed cache settings, and Portal detached-route fixture
passed 5/5 after rebuilding the configured native bootstrap driver.
Existing Python physical provider plus fixed Telegram result/reminder
projection regressions 32/32. Both C++ notice/deadline owner drivers
passed including late commit/demand, old capability refusal, cancelled
action suppression and shutdown waiting for the exact result receipt.

Generated CachePaidDeadlinePhase conformance and TLC three positive
models plus eight expected mutants passed; the five new mutant
obligations are wrong result route, publication before action join,
commit after cancelled action, lost commit and release before result
join. No handwritten lifecycle topology added.

An unsuppressed installed hot Compact Memcheck success passed on the
capability build before the final diagnostic/route guard tightening.
The actual process had 240 definite and 1,504 possible bytes in the
previously independently reproduced pydantic_core/rpds import
allocations, zero indirect bytes, six loss contexts, no invalid memory
access, and only the three standard descriptors remaining. This is not
a whole-process zero-leak claim. Log:
build/native-resident-cutover-direct/paid-installed-memcheck-hot-compact.log.
The earlier direct native Dialogue-only hot success showed zero
definite/indirect/possible loss and zero access errors.

The paid heartbeat and automatic semantic Compact module is now mounted
on the actual configured native human graph. The larger production
source gate (18 old construction/effect sites), remaining agent/tool
execution, extension publication/retirement, non-image artifact,
Bunshin and full release verification remain outstanding. No production
activation or external provider request.

### Closed historical artifact projection and early reference retirement admission

The independent Native Memory/History composition now explicitly selects
the unavailable-content projection for *settled* historical artifact
references when no live Artifact owner is mounted. It renders the same
ordered text as the legacy no-owner model view, from the sealed reference
descriptor only. The L1 record, identity, original parts, local metadata
and archival span remain unchanged. Neither host file paths, external
fetches, new artifact reads, nor tool actions are admitted. The standalone
owner's fresh/active artifact input still refuses unresolved references;
legacy mixed bridge TurnTables retain their original strict default.
Compact uses the same projected request view before the metadata filter;
its original FrozenSpanPin remains the archive and install authority.

The real reference-retirement guard exposed an additional correctness
issue during actual Compact: a still-owned historical artifact could
successfully reach generation and archive staging but then fail at
installation because no reference-protection owner was mounted. The
same typed retirement check is now shared at the earliest Compact
admission and at the actual install/reset boundary. It is not a
compatibility metadata whitelist. Unowned live references are not
reclassified or dropped; the pre-existing explicit `unavailable:`
sentinel contract is unchanged. A failed preflight admits no model
request and no archive effect, and the original conversation remains
available for the next ordinary turn.

Checked Release/no-exceptions pal-native, common bootstrap and
Dialogue driver rebuilt. Two actual private common Resident fixtures
start from an authenticated checkpoint containing two independent
legacy-authored references and multiple ordered text parts. Both
compare the ordinary provider wire exactly against pinned Python
27874658, including missing fields and UTF-8; both preserve the exact
L1 parts across restart and the next ordinary commit. The sentinel
fixture also compacts and verifies its wire, original-caption archive,
and the next summary-based generation. The unowned-reference fixture
proves a typed not-submitted Compact refusal and a subsequent healthy
ordinary turn, with no archive output. Both passed. Five existing
resident effects (including new unresolved artifact refusal), semantic
Compact, passive modules, switch and reset regressions passed, and the
actual direct paid hot Compact regression passed: 8 focused cases.
Both new historical fixtures also passed unsuppressed Valgrind on
six process lifetimes; the four logged common-resident lifetimes had
zero definite/indirect/possible loss, zero access errors and exactly
three standard descriptors remaining. Logs:
build/native-resident-cutover-direct/historical-artifact-memcheck.log.
Generated DialoguePhase conformance and TLC two positive checks and
two expected mutants (submission without ownership preflight, retirement
without recheck) passed. No new runtime state machine.

This is not a live non-image Artifact ingestion/protection owner.
Actual attachment acceptance and reference retirement for still-owned
artifacts remain outstanding. The actual source audit still refuses 18
construction/effect sites and the binary does not advertise production
run. No production activation or external provider request.

### Major-stage regression and independent ordinary-resident performance

Evidence source cf1446dc450b5558eea00b87858daa987f210175;
checked GCC Release (-O3 -DNDEBUG), actual no-exceptions resident, checked
Lease, PAL_NATIVE_BUILD_RESIDENT_OWNER=ON, PAL_NATIVE_BUILD_LIVE=OFF.
The full 73-task local rebuild succeeded. This is the independent
common human resident, not the old mixed Python/native bootstrap.

- CTest: 119/119. Four Shape SDK/independent recording and image corpus:
  401/401. Dialogue: 67/67. Bundle deployment: 84/84. Actual installed
  Telegram/provider and physical queue: 129/129.
- Independent pinned legacy dialogue/wire and selected architecture oracle:
  21 passed, 2 opt-in performance cases skipped in that invocation.
  Both performance cases were subsequently explicitly run. An earlier
  mixed-mode oracle invocation skipped six cases because its legacy-root
  environment was absent; that invocation is not parity evidence.
  Existing artifact/ingress/compact reference regression: 19 passed.
- Domain mypy: 132 files clean after correcting the new physical queue
  result variant name and using the actual typed delivery error property
  (cf1446dc). Formal inventory passed; full Dialogue relation conformance
  and TLC passed 46 positive models and 180 expected mutants.
- The architecture suite initially had 22 successes and one dynamic-access
  failure. After the typed delivery correction, the remaining inventory is
  27 unexpected dynamic access sites in 10 unchanged files of the mixed
  implementation. The gate remains open; no exceptions were added.

Two sequential independent A/B runs used pinned Python 27874658 vs the
actual standalone native common graph, private loopback provider fixtures,
104 turns per process (4 warmup, 100 measured), alternating launch order.
No real provider, tool call, or production runtime was used.

| Order | Runtime | p50 ms | p95 ms | p99 ms | RSS MiB | PSS MiB | Peak MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| legacy first | Legacy | 218.363 | 412.876 | 466.593 | 213.93 | 191.50 | 218.86 |
| legacy first | Native | 2.233 | 4.264 | 5.173 | 34.12 | 22.86 | 37.22 |
| native first | Native | 2.350 | 4.200 | 5.220 | 34.06 | 22.89 | 37.18 |
| native first | Legacy | 222.810 | 412.849 | 471.310 | 214.17 | 191.65 | 218.91 |

Both completed all commits and asserted correct checkpoint sequence 312.
Native warm median RSS is about 84% lower in this fixture. Native ordinary
local round latency is substantially lower; these are not matched full
production workloads. The Native graph uses tool_choice=none and
different prompt/extension surfaces: first/last wire request bodies
4565/19603 bytes vs legacy 60622/75660. Do not extrapolate these numbers
to complete agent or remote-provider latency.

Local evidence is retained under build/native-resident-cutover-direct/:
cf1446dc-phase-evidence/ contains logs, source-gate.json and hashes;
cf1446dc-common-benchmark-{legacy-first,native-first}.json contain exact
measurements. The benchmarked executable SHA256 is
bd02c4f4f0946aec16a4b3fd842bcd7880e6a7265d44e9dca77f9c6e1c8c7c7b.
The build's loose source audit still refuses the same 18 construction/
effect sites (not 18 separate modules), and the executable does not
advertise production run. Full extension/effect graph, active artifact
ownership, Bunshin, legacy retirement, and end-to-end release acceptance
remain open. No activation, push, or production traffic.

### Cold terminal Artifact retirement evidence on the actual resident

The common human graph now observes legacy terminal Artifact ownership
during authenticated cold History recovery, while its existing exact
runtime/package lease is continuously held. This is a passive
composition without an Artifact writer or fresh artifact admission.
The read-only SQLite observation queries only the exact existing
History reference IDs in scope pal:resident in one transaction. No
external asset path is opened, no content is read, and no row is
modified. The required terminal tombstone is the legacy manager's
retired status, zero path/size custody, exactly complete cleanup
metadata, and absence of representation and hot-state rows.

The detached typed evidence is retained with ColdMemory, not in
semantic IR or persistent checkpoint metadata. The actual shared
Compact/Reset retirement guard checks coverage of the exact current
references before retirement. Unknown, partial, foreign, malformed
or still-owned records confer no proof. A failed database observation
does not prevent ordinary historical dialogue; it yields explicit
reference-owner refusal when retirement would require missing proof.
Other snapshot/result reference obligations are unchanged. The
bounded passive graph has no writer that can recreate the observed
terminal handlers under the held lease. A future live Artifact owner
must instead provide its own actual protection/retirement transaction,
not reuse this passive observation as authority.

Checked Release/no-exceptions resident, ColdMemory checkpoint driver
and Dialogue driver rebuilt. All 16 actual private resident fixtures
passed against the pinned independent legacy historical wire oracle:
existing unavailable sentinel and missing database refusal, completed
retirement with Compact and Reset, and refusals for pending cleanup
(including Reset), retiring state, another scope, retained path/size,
cleanup error, owned-source marker, representation, hot state, partial
ID coverage, malformed JSON, and duplicate cleanup metadata. Both
successful retirement operations preserve the original daily archive
and permit subsequent generation. Refusals preserve the raw L1,
submit no Compact generation, stage no archive, and permit the next
ordinary turn. Artifact database rows are asserted unchanged throughout
each schema-bearing fixture.

Focused CTest Memory/Dialogue owner tests 8/8; generated DialoguePhase
conformance and reference retirement TLC two positive checks and two
expected counterexamples passed. Unsuppressed Valgrind terminal
Compact and pending Reset refusal fixtures 2/2; across the four logged
common-resident lifetimes no definite/indirect/possible loss, no
memory-access errors, and exactly three standard descriptors at exit.
Evidence: build/native-resident-cutover-direct/retired-artifact-evidence/.

This closes the existing fully-cleaned historical Artifact retirement
case, not live non-image ingestion/protection or general extension
publication. No new lifecycle state machine. Source admission still
refuses 18 construction/effect sites; production run is not advertised.
No production activation, real model submission, or push.

### Actual Native human Reset confirmation on the installed Telegram route

The previously text-only /reset confirmation now mounts on the existing
Native Human PendingControl owner. An exact reset offer produces distinct
one-use confirm/cancel tokens; every presentation rotates both even when
the textual request and domain ticket are renewed. Scope, pending kind,
identity and token are validated before entering the control transition.
Confirm uses the existing profile admission and durable reset transaction.
Cancel retires the local draft, joins the actual domain reset-discard
receipt, and only then presents success. Neither interaction is visible
to the model or changes the tool surface. Text confirmation is preserved
for transports without the explicit new capability.

Generated HumanResidentControlPhase adds the explicit Idle/DiscardReset
edge. HumanResidentResetSafety includes cancellation, and the new
HumanResetCardSafety payload model verifies exact revision/scope,
one-use selection, cancellation isolation and cleanup join. The actual
relation and all dependent resident/paid hot control models passed:
10 positive checks, 31 expected mutant counterexamples. Native physical
language image ABI 20 and Telegram 0.3.11 advertise reset_confirmation
independently of model confirmation and cache capabilities.

Checked Release/no-exceptions resident and owner drivers rebuilt. The
initial actual installed Telegram dogfood exposed a missing initial
ResetDiscardRequest effect admission; fixed it and reran the installed
fixture successfully. Actual Telegram confirms the renewed card,
wrong/replayed message, scope, cancelled selection, domain-retired card,
and the final real reset with archive and next generation. An independent
native physical queue fixture also injects old revision, wrong scope,
wrong choice and replay directly, proving that the resident itself
rejects them even without Telegram's physical presentation guard.
All 67 Telegram/physical provider module cases, four focused native
Dialogue reset/control cases, and both direct physical queue selection
cases passed. Domain mypy 132 files clean; formal inventory passed.

Unsuppressed Memcheck of the actual installed Reset card fixture passed
its functional assertions, with three standard descriptors at exit,
zero indirect loss and no memory-access errors. Six loss contexts
remain in pydantic_core/rpds Python extension allocation stacks
(240 definite bytes and 1,584 possible bytes). These are the same
third-party stack families as the independently observed import baseline;
the possible-loss byte count in this run is 80 larger than the
previous 1,504-byte import baseline. This is not a whole-process
zero-leak claim and no losses were suppressed. Logs and exact executable
hash: build/native-resident-cutover-direct/reset-card-evidence/.

The full generic extension control catalogue and remaining agent
execution, Artifact ingestion/protection, Bunshin and release gates are
not claimed complete. Source gate remains at 18 old construction/effect
sites, and production run is unadvertised. No activation, real provider
submission, or push.

### Actual Native Model/Think menus on the human physical graph

The actual Model catalogue and target/current effort receipt now admit
an optional human menu on the selected physical route. A menu owns one
generic PendingControl with exact scope, catalogue generation, a real
60-second steady-clock deadline, and a closed set of typed native
Model/Think choices. Endpoint and effort values originate exclusively
from the native catalogue response, not provider arguments or model
text. A selected opaque token consumes the pending control and passes
the exact typed command to the existing native model/effort route,
including the existing independent switch confirmation/Compact guard.
Invalid/stale selections cannot retire a different current menu.
Intervening legitimate human input, model refresh, host close and
automatic hot Compact retire the old menu. HumanLine now uses a single
choice variant for model advice, reset and menu selections.

Physical-language image ABI 21 and Telegram 0.3.12 explicitly advertise
model_menu. The complete existing text views remain on older provider
capabilities. The first real installed dogfood exposed that "no live
effort update" is not the same as an unavailable future-turn effort
setting; corrected menu admission to use the declared Model levels and
leave policy/setting validation to Model. The direct actual queue and
installed Telegram both passed menu navigation, switch confirmation,
effort update, stale scope/revision/token, replay, and next-generation
wire assertions. No menu text or token enters model history.

Checked Release/no-exceptions native resident, Dialogue and physical
driver rebuilt. Five focused installed Telegram controls/parser, three
direct physical selection cases, thirty physical queue/Dialogue
regressions and three actual installed Memory/cache compatibility
cases passed (41 focused tests). Mypy 132 files clean and formal
inventory passed. Existing generated resident relation conformance and
TLC 7 positive checks plus 28 expected mutants passed, including new
HumanModelMenuSafety exact scope/revision/generation/deadline guards.
No handwritten runtime lifecycle was added.

Actual installed model-menu Memcheck passed functional assertions.
Unsuppressed: 240 definite and 1,664 possible bytes, zero indirect
loss, nine loss contexts solely in pydantic_core/rpds extension stacks,
no memory-access errors, exactly three standard descriptors at exit.
Independent import-only run of the rebuilt embedded driver returned
240 definite and 1,696 possible bytes in eight contexts in the same
third-party stack families. Do not claim whole-process zero loss.
Evidence: build/native-resident-cutover-direct/model-menu-evidence/.

Generic extensible human control registry and the remaining agent
effect graph, live non-image Artifact owner, Bunshin, legacy retirement
and production release verification remain open. The actual source gate
still refuses 18 old construction/effect sites and production run is
unadvertised. No activation, real provider submission or push.

### Closed inline historical logical result retirement

Actual ordinary native history can replay settled inline historical
ToolCall/ToolResult records, but manual semantic Compact previously refused
all such history and both Compact and Reset refused any logical result ID.
The passive state-only Execution owner now prepares a detached successor
through its generated snapshot restore transaction, retiring only IDs removed
by the selected whole-record cut in the resident lifetime. The retained
suffix inventory prevents retirement of shared IDs. Other lifetimes and
unrelated data survive Compact; Reset uses the existing fresh graph.
The proof binds the exact table/epoch/cut and the candidate Execution
contribution digest; Compact also rechecks all live passive contribution
bytes before publishing the detached graph. Memory and the resulting module
contributions persist together. Physical result snapshots, ambiguous legacy
references and unretired Artifact owners still refuse admission. No tool
route, physical file access or new operation authority was mounted.

Manual semantic summarization accepts only closed, matched inline historical
call/result data with no external snapshot or replay-result reference, and
retains the existing no-tools model policy. Paid hot and provider-opaque
Compact keep their narrower historical admission; those cases are not
claimed migrated by this work. No new lifecycle topology was introduced.

Checked Release/no-exceptions build: 31 incremental build tasks, eight
focused Native CTest cases, 20 actual historic logical/artifact resident
cases and 17 focused actual bundle cases passed. The four new actual cases
use an independently pinned legacy process for history wire and logical
retirement expectations, and assert Compact, Reset, failed candidate and
physical reference refusal with no lost original state on failure. The
passive owner driver additionally checks exact proof, tampered payload,
unchanged live graph and refusal of a stale passive source. Generated
DialoguePhase relation and TLC passed three positive cases and seven
expected mutant counterexamples; the reference retirement checks now also
run in the main Dialogue checker. Formal inventory and diff checks passed.
Unsuppressed passive driver Memcheck: zero definite, indirect or possible
loss and zero errors (200 bytes still reachable). The actual Compact and
failed-candidate resident fixtures also passed with Memcheck configured to
fail on access errors or definite/indirect/possible losses. Evidence:
`build/native-resident-cutover-direct/logical-retirement-evidence/`.

The complete model-facing execution graph, generic extension lifecycle,
active Artifact owner, Bunshin composition, legacy retirement and the full
release validation remain open. Source gate still refuses 18 old owner
construction/effect sites; production run remains unadvertised. No live
provider calls, deployment or push.

### All four historical shapes and detached opaque Compact

The logical retirement cold recovery is now exercised through four actual
selected shape images, not just Completion. Each of the 16 shape/operation
cases uses independently pinned legacy 27874658 to produce the exact
historical call/result wire rows and logical state. Ordinary generation
and semantic Compact assert the unique contiguous historical wire segment;
Reset, failed semantic candidate and physical snapshot refusal assert the
same durable ownership behavior. All four shapes passed. The endpoint's
tool declaration is empty throughout and no tool is invoked.

The new actual Responses opaque fixture reproduced a second unsupported
historical operation: the former opaque Model preparation guard rejected
closed inline historical exchanges before submission. Detached semantic
and opaque compaction now share the same closed-inline-history admission.
Every call group has to close before another message group begins, and
external result references remain refused. The opaque output guard stays
unchanged: only ordinary text, reasoning and opaque continuity are admitted;
a synthetic provider result containing a function call is refused, as is
an invalid encrypted marker. The actual fixture compares ordered historical
wire, checks logical retirement and reopens the persisted native opaque
window on the next ordinary turn. Both rejected provider candidates preserve
the original Memory and logical state. Paid hot Compact retains its distinct
carrier admission, rather than treating the detached route as cache proof.

Direct TurnTable regression checks a result ID shared by L and retained R,
whole-cut versus reset, no-op cut and invalid cut. Direct Dialogue guard
checks closed parallel results, orphan, incomplete, mismatched, duplicate,
interleaved and external result references. No runtime topology or ABI change.

Checked Release/no-exceptions: 32 incremental resident build tasks, two
TurnTable driver build tasks. 19 historical logical cases, 16 historical
artifact cases, 16 selected bundle regressions, 15 opaque Model/Dialogue
regressions, 4 paid hot regressions and 9 Native CTest cases passed.
Generated DialoguePhase conformance and reference-retirement TLC: three
positive checks, seven expected mutants. Formal inventory passed.
Unsuppressed actual opaque success and rejected provider output Memcheck:
two fixtures passed, with five logged common resident lifetimes each
showing zero definite/indirect/possible loss, zero memory errors and
exactly three standard descriptors remaining at exit. Evidence:
`build/native-resident-cutover-direct/historical-shape-opaque-evidence/`.

This closes detached historical inline compaction on the tested four
shape and opaque routes; it does not mount active tools, physical artifact
protection, a complete extension lifecycle or Bunshin. Source gate still
refuses 18 legacy construction/effect sites and public production run.
No activation, push, or real provider traffic.

### One atomic Native human command roster with independent domain mounts

The actual HumanDialogueSession previously published all selected commands
under one synthetic `native.human.dialogue` mount, including optional
Review and Cache Reminder controls. The existing RouteRegistry now accepts
a batch of separate typed contributions and performs one generation CAS
against its generated mount relation. Whole-batch validation rejects a
collision with either a live route or another candidate, before any route
is visible. Withdrawal likewise validates all exact mount numbers before
retiring any of them; unrelated mounts survive. Single-install/withdraw
adapters retain the existing ABI and result semantics.

The common resident now assigns each command an explicit domain in its
authoritative declaration: Resident, Model, Memory, Memory Review or Cache
Reminder. It publishes exactly the selected domain mounts at startup and
joins their exact batch retirement at close. A constexpr slot table checks
that each dispatch's resolved mount belongs to that command's domain.
The human catalogue uses the committed route rows and exact aliases, while
retaining its prior presentation order and public status shape. No model
tool registry or arbitrary callback authority is added.

The new actual installed-roster regression selects the real first-party
Cache Reminder declaration enabled and disabled, without initializing
Python. It checks the real /control text and /cache_policy success/refusal,
other domain controls, and that both control requests make no model
submission. Existing empty/disabled rosters also exercise the absence
route. Native batch tests include a later conflict, invalid name, duplicate
withdrawal, unknown mount, same-slot different-domain isolation, aliases,
preservation of unrelated mounts and stale replacement pins.

Final direct Release/no-exceptions resident and driver rebuild passed:
16 selected resident/bundle regressions, 12 actual installed declaration
cases, 14 actual Telegram Model/Think/Reset/Cache/Review cases, and five
Native CTest cases. Rebuilt the actual rich Portal extension and passed
48 existing human control/lexer/pending regressions against it. Domain
mypy 132 files and formal inventory passed. Generated mount/pending/model
selection conformance and TLC: nine positive cases and 15 expected
mutants, including the new batch payload model (one positive and six
mutants). No new handwritten runtime state machine.

Actual enabled- and disabled-Cache resident Memcheck in short private
runtime roots passed both fixtures: zero definite, indirect or possible
loss, zero memory-access errors, three standard descriptors at exit.
The first Memcheck invocation used a workspace-relative base path too
long for a Unix-domain socket; this correctly refused startup and was
rerun in short temporary roots. Evidence:
`build/native-resident-cutover-direct/control-domain-evidence/`.

This is independent publication of the existing native domain controls,
not generic production extension callback publication or a dynamic plugin
lifecycle. The full native agent effect graph, active Artifact ownership,
Bunshin and release gates remain open. Source gate still refuses 18 old
construction/effect sites. No activation, real model calls or push.

### Actual passive historical ResultSnapshot custody and durable replay

The independent resident formerly refused all historical physical snapshot
references at restore/checkpoint, even without any live tool action. The
existing Execution SnapshotLedger is now owned by the same detached
Execution v2 module that restores the logical clock. Cold preparation
validates canonical managed-root identities and conflicts, restores the
authenticated module and original History inventory, and binds each
surviving per-turn reference owner after interrupted-record repair.
It disables reclamation through the generated Ledger relation before
releasing the restoring owner. No snapshot bytes, preview, capture,
file mutation, sweep or tool route are mounted.

The normal native checkpoint capture now receives a typed custody proof
only from the actual recovered owner. It binds the exact table identity,
reference-bearing turn tokens, immutable snapshot content identities and
execution contribution digest. Shared references across turns do not
duplicate physical ownership records; origin and coverage remain
descriptive in the unchanged raw History. The native cold receipt
rejects conflicting physical identity even within one record (the older
bridge reader retains its existing explicit behavior). Unbound durable
references are conserved too, including metadata for a missing managed
file. Native Compact and Reset still explicitly refuse any physical
snapshot retirement requirement, before a model or archive submission,
until reclamation/retirement custody is connected.

An actual new two-turn fixture reproduced a further issue in the first
implementation: the aggregate checkpoint inventory lists duplicate
references across turns, causing durable save to refuse even though the
ordinary response completed. The final proof checks the physical identity
set and exact reference-bearing turns instead of treating duplicates as
conflicts. Eleven actual private common-resident cases use the pinned
legacy codec for historical wire and records: all four shapes, missing
file, module-only/history-only, shared reference, conflicting module or
same-history identities and symlink refusal. Accepted cases assert all
three durable points of each ordinary turn and original L1 bytes,
successful restart, refusal of unsafe retirement, and unchanged fixture
files without any file content entering the request. The native driver
also checks distinct table/turn tokens, wrong digest, tampered contribution,
duplicate physical identity with differing descriptive metadata and
unbound preservation.

Final actual checked Release/no-exceptions rebuild: 38 tasks, 46
historical logical/physical/artifact regressions, 17 selected bundle cases,
13 Native CTests; all passed. Generated SnapshotRef and SnapshotLedger
relation conformance and TLC: five positive cases and 20 expected
mutants, including eight custody payload mutants. Domain mypy 132 files,
formal inventory and diff checks passed. Unsuppressed Memcheck of the
direct owner and the actual shared/missing-snapshot resident fixtures
passed. Four logged common resident lifetimes report zero definite,
indirect or possible loss, zero memory-access errors and exactly three
standard descriptors at exit; the direct driver reports zero errors
and 200 reachable bytes. Evidence:
`build/native-resident-cutover-direct/snapshot-custody-evidence/`.

This closes historical metadata custody and routine checkpoint
preservation, not physical snapshot retirement, active tool execution
or Artifact ingestion. Generic extension lifecycle, Bunshin and the
full release gates also remain open. Source admission still refuses
18 legacy construction/effect sites; no activation, external provider
traffic or push.

### Confirmed native Reset transfers physical snapshot ownership to durable debt

An explicitly confirmed Reset can now retire physical-reference-bearing
History without losing the old Execution records. Its detached passive
successor clears logical state and checklist as before, conserves every
physical reference, and marks only IDs proven to belong to the retiring
resident History for pending reclamation. Unbound records remain
conserved and are not promoted into cleanup authority. The backward-
readable Execution v2 nested result-snapshot state retains its exact
`refs` array with an optional nonempty `pending_retirements` ID array.
Cold decode explicitly validates the subset, uniqueness and disjointness
from current History ownership. No physical cleanup effect is mounted.

The actual Reset transaction consumes a separately minted SnapshotResetProof
from the passive owner. It binds the exact source table and reference-
bearing turn tokens, physical identities, and the exact successor Execution
contribution digest, checked against the same native archive capture and
original durable checkpoint. The existing logical retirement receipt is
also required. Legacy reference and terminal Artifact guards remain.
Memory and the successor Execution contribution (including debt) publish
in the same durable reset commit; refusal does not mutate either owner.
Reset and /status conditionally present the pending count, including after
restart. Successful Reset means the dialogue and archive are committed;
the physical cleanup remains an explicit outstanding obligation. Compact
still refuses physical-reference retirement.

Actual historical snapshot fixtures now cover 15 cases: four Shapes,
shared, missing, module-only and history-only refs, malformed/conflicting
debt, invalid physical identity, symlink, and private archive storage
faults both prior to durable reset and after durable save. The precommit
fault preserves the original authenticated checkpoint byte-level logical
state, with no debt. The postcommit archive fault publishes the exact
new checkpoint with debt but refuses readiness; after repairing the private
calendar obstruction, cold reconciliation and subsequent ordinary turn
preserve the correct debt and files. All successful cases assert the
exact sequence, archive, cleared L1/logical owners, next ordinary
provider request, unchanged files and debt across restart.

Checked Release/no-exceptions build completed. 50 historical regression
cases, eight actual reset/configuration dialogue cases and 12 Native
CTest cases passed. The direct owner driver checks a detached reset's
exact proofs, old-owner preservation, unrelated unbound reference,
reintroduced debt owner and invalid ID refusal. Formal inventory and
mypy 132 files passed. Generated ResidentResetCommit relation conformance
and TLC: three positive cases and 13 expected mutants, including seven
new payload-guard mutants. Unsuppressed Memcheck of both actual shared
and postcommit-failure fixtures: seven logged common resident lifetimes,
all zero definite/indirect/possible loss, zero access errors and three
standard FDs at exit. Direct driver zero errors and 200 reachable bytes.
Evidence: `build/native-resident-cutover-direct/snapshot-reset-debt-evidence/`.

The next requirement for this lifecycle is an exact durable-debt consumer
and joined reclamation receipt; no file reads/deletes or active tool routes
were added here. Active Artifact ingestion, complete extension graph,
Bunshin and full release gates remain open. Source gate refuses the 18
old construction/effect sites. No production activation, external
provider calls or push.

#### Physical retirement effect: exact managed-file identity

The private persistence effect now has a separate strict removal contract
for the durable Reset debt consumer. It accepts only the declared runtime's
`data/result-snapshots/<32 lowercase hex>.txt` identity, opens directory
components without following symlinks, refuses nonregular or unexpected
size/digest objects, and synchronizes the containing directory after unlink.
A missing managed name is a replayable success only after synchronizing
the existing containing directory (or existing parent of an absent managed
directory). Missing runtime root is an error. An error after removal
retains the removed flag and is not a successful retirement receipt.
The effect assumes the same cooperative/private runtime storage ownership
as the journal; it is not a defense against unrestricted concurrent
same-user filesystem changes.

The direct exception-disabled snapshot file driver now verifies exact
removal, same-size wrong bytes, symlink, directory, mismatched path,
intermediate symlink, absent runtime and idempotent replay. An unrelated
managed-looking record and an unrelated file remain unchanged. The
focused CTest passed; unsuppressed Valgrind reports zero allocated bytes
at exit, zero errors and three standard descriptors. No production effect
has been mounted: the authenticated-debt batch, FF lane receipt join
and durable acknowledgement still need to be connected to the actual
resident before this lifecycle can be counted complete.

#### Detached Execution acknowledgement and exact journal transaction

The actual passive Execution owner now prepares a move-only cleanup plan
containing its exact source contribution, the detached successor
contribution and the ordered physical references to retire. Its candidate
is built through the same generated restore transaction; logical and
checklist owners, unrelated unbound records and current per-turn History
custody survive. Preparation never changes the live owner. A source with
no outstanding debt or conflicting current History reference is refused.

The journal's narrow retirement transaction independently checks the
authenticated head sequence, exact Execution v2 payload, and the proposed
successor's exact subtraction of the entire durable debt. It encodes
only the result-snapshots delta before any physical effort. A single
exclusive journal fence spans validation, the exact managed-file effects
and the acknowledgement commit. A partial physical failure preserves all
durable debt, and a retry joins already absent files. Only a successful
complete receipt commits the subtraction; it does not rebuild or modify
the frozen history or its journal revision cursor. No arbitrary path,
sweep, general module mutation or external operation is exposed.

The checked Release/no-exceptions dialogue driver exercised the actual
passive owner and journal on a private runtime: stale head refusal,
two-file debt with a partial digest failure after the first removal,
unchanged original debt, successful retry and authenticated readback
equal to the exact detached candidate. It also verifies that the
preparation preserves a distinct current History binding and unbound
reference. The focused CTest passed. Memcheck reports zero definite,
indirect or possible loss and zero access errors, with 328 reachable bytes
in the Lease registry. The new Journal payload companion passed TLC with
three expected counterexamples (unbound deletion, early acknowledgement,
early publication). It is included in the existing persistence formal
gate; no extra lifecycle transition was introduced. Evidence:
`build/native-resident-cutover-direct/snapshot-cleanup-evidence/`.

This establishes the owner and durable transaction, not yet the actual
resident join. Next connect the FF reset/cold-reconciliation receipts to the
detached candidate, revalidate current Memory custody at admission,
publish only the exact committed sequence, and cover actual resident
failure/restart cases. No production activation or cleanup route yet.

#### Actual FF Reset and cold recovery join physical snapshot acknowledgement

The actual native common resident now closes the confirmed Reset
physical-snapshot lifecycle. A detached successor owns the durable debt,
and a separately prepared acknowledgement graph owns precisely the
retained records. The one existing FF Reset storage receipt first
commits the new History/Execution state and reconciles the calendar
archive. Only then may the storage lane reacquire the exact authenticated
journal head and execute the private debt transaction. The same bound
archive receipt settles outstanding debt at cold startup. There is no
new externally callable file or execution route and no per-turn scan.

Memory verifies the exact successor contribution at Reset admission,
and current plus original durable History disjointness at cold admission.
It joins the exact cleanup count, manifest, sequence, changed receipt
and absence of failures. Successful Reset advances by two sequences when
there was real debt, and by the existing single sequence otherwise.
The separate cleanup acknowledgement does not change the History cursor.
Dialogue publishes the cleaned auxiliary owner only after the exact
receipt. Archive or cleanup failure retains the durable recovery point;
the actual resident refuses readiness rather than falsely reporting a
fully completed reset. A subsequent authenticated cold recovery retries
identical debt, including missing managed files. A post-commit archive
failure cannot trigger physical cleanup. Typed diagnostics carry
requested/confirmed counts, journal extent and the physical error stage
without publishing file contents.

Actual four-shape/history-only/shared/missing/module-only fixtures now
verify both durable sequences and exact retained inventories. The new
mixed fixture proves that unbound records are not deleted. A second new
fixture substitutes same-size wrong bytes after startup, observes
the published Reset and failed cleanup receipt, verifies that a cold
attempt still refuses and preserves the exact debt, then restores the
private original and verifies cold acknowledgement and ordinary chat.
The existing precommit and postcommit archive failures now verify no
early removal, and recovery of the committed debt after the obstruction
is repaired. Native Compact still refuses physical-history retirement.
The direct owner/journal also injects uncertain acknowledgement-head
sync after both physical receipts; no exact receipt is manufactured,
retry before authenticated observation refuses, and a new journal
reads the actual committed head.

Final checked Release/no-exceptions build and independent private
resident validation: 52 historical regressions, 13 Native CTests,
12 positive TLC cases and 34 expected mutants on the persistence gate
(including the new no-cleanup-before-archive mutant), and domain mypy
132 files plus formal inventory. The actual mixed, partial archive
failure and cleanup failure/restart cases ran unsuppressed under
Memcheck: ten logged resident lifetimes, all zero definite, indirect
or possible loss, zero memory-access errors, three standard descriptors.
Direct owner/journal Memcheck likewise zero loss/errors (328 reachable
Lease registry bytes). Evidence:
`build/native-resident-cutover-direct/snapshot-resident-join-evidence/`.

This closes physical Reset/restart cleanup, not physical Compact,
active Artifact ingestion, the full extension graph or Bunshin
composition. Known source admission still refuses 18 legacy sites and
the independent binary does not advertise production run. No production
activation, real provider traffic or push.

#### Actual Native Compact transfers only retired L snapshot custody

The cold Compact admission now derives the exact source and retained
physical reference inventories from the actual History table and its
whole-turn cut. The detached Execution owner verifies the reference-
bearing record tokens and immutable physical identities on both sides,
conserves its entire inventory, and assigns debt only to identities in
the retiring prefix which are absent from the retained suffix. Shared
L/R identities and unrelated unbound records remain live. The candidate
also uses the established logical-result retirement transaction; it
preserves unrelated logical/checklist state. Source tokens and the
successor contribution digest are checked again before install, and the
new checkpoint joins the exact retained History custody proof. The
unchanged R nodes are not rebuilt.

Manual semantic and detached opaque Compact can now replay a closed
historical inline result carrying local snapshot metadata, with no
tool surface or snapshot access. No managed path or file body enters
the model wire. The opaque result is still restricted to the existing
ordinary successor layout; the paid hot path remains strictly ordinary
text. Only after the actual compact checkpoint and archive have joined
does the existing FF debt consumer reclaim exact retired files. The
post-ack sequence and retained owner publish together; a failed physical
receipt retains the durable debt, fences further ingress, and cold
recovery retries after authenticating the actual head.

The new actual-private-resident fixtures cover the four semantic Shapes,
detached opaque Compact, an unbound-only inventory (no extra ack write),
a mixed inventory, a refused summary, a failed physical receipt and
cold recovery, and a closed partial cut where one physical identity
belongs only to L and another is shared by L and R. The partial-cut case
checks byte-identical R records, exact retained metadata and file,
ordinary generation in the same resident, and a new resident after
restart. The direct owner tests exercise wrong retained tokens and
payload, exact detached debt, zero-debt shared custody and paid
compact refusal; no actual tool or file access was introduced.

Final checked Release/no-exceptions rebuild: 62 historical regressions,
12 active-tail/automatic-Compact bundle cases, eight independent legacy
handoff and cross-shape cases, 13 Native CTests, all passed. The generated
Dialogue relation and reference-retirement companions passed four
positive TLC checks and 13 expected mutants (six new physical-cut
mutants). Formal inventory and domain mypy 132 files passed. Selected
actual shared-right, opaque and cleanup-failure/restart fixtures ran
under unsuppressed Memcheck: eight logged resident lifetimes, zero
definite/indirect/possible loss, zero access errors, three standard FDs.
Direct owner driver zero loss/errors with 568 reachable Lease registry
bytes. Evidence:
`build/native-resident-cutover-direct/snapshot-compact-evidence/`.

This closes closed-history physical custody, Compact and Reset on the
actual private resident, including mixed retained/reclaimed inventory.
It is not completion of active result capture, Artifact ingestion,
generic extension graph, Bunshin or the full release gates. The paid
hot carrier remains intentionally ordinary-text-only. Source admission
still refuses 18 legacy construction/effect sites; no production
activation, external provider calls or push.

### Installed plugin declaration owner and live native facet inventory

The installed common resident now retains the exact startup plugin
roster obtained under its real runtime/package lease, rather than
discarding the generic declaration inventory when selecting the
supported passive and Memory-review facets. A separate, human-only
Native Configuration domain publishes `plugins.inspect` only for that
installed composition. Its exact query is admitted by, and settled
through, the existing generated native module/port work authority;
the uninstalled/diagnostic composition has no such port. The local
native CLI `plugins inspect` uses the existing configuration listener
and never falls back to an offline read after a live refusal.

The response explicitly separates startup desired declaration metadata
from actual native facet bindings. It does not declare an enabled
manifest to be a loaded plugin. The restored checklist owner and
published cache-control facet are joined at host composition; active
and detached Memory-review providers are projected only from exact
current membership and observed immutable declaration lineage.
An installed provider introduced after startup appears in the live
binding list, not falsely in the startup declaration snapshot;
retirement removes its binding. An attempted changed declaration
cannot relabel a mounted provider. Unsupported, disabled and
missing-dependency declarations remain visible without importing
their entrypoints. No new model-facing operation, package mutation
or arbitrary plugin execution route is exposed.

The two actual Native-only installed fixtures compare every declaration
field with cold `check-plugin-roster`, verify enabled/disabled/unsupported
distinctions, no Python initialization and no provider requests, and
prove that changing a persisted preference does not falsely relabel
the startup observation or mounted graph. The existing three installed
Memory provider lifecycle cases now also assert the live binding
inventory before/after actual attach/detach, exact version preservation
on replacement refusal, and parameter rejection on the read-only port.
The direct configuration driver verifies optional-domain omission,
wrong-domain binding, exact outstanding-work retirement and absence
on non-installed composition.

Checked Release/no-exceptions rebuild and focused regression:
70 pytest cases, four Native CTests, formal directory model plus four
expected mutants (including omitted installed domain), domain mypy
132 files and formal inventory all passed. Two actual Native-only
enabled/disabled lifetimes under unsuppressed Memcheck have zero
definite/indirect/possible losses, zero access errors and three
standard FDs. Evidence:
`build/native-resident-cutover-direct/plugin-inventory-evidence/`.

This is the independent read-only installed declaration/facet owner,
not full generic plugin attachment or migration of model-facing
introspection. The observation scope is deliberately explicit; it
does not pretend to be a refreshed desired registry or complete
production graph. Source gate still refuses 18 legacy sites. No
production activation, push or external model calls.

### Actual FF current installed declaration observation

The installed human-only configuration port now reports three independent
facts: the immutable startup declaration snapshot, a newly joined read-only
declaration observation, and the exact actual native facet membership.
The current observation uses a constexpr FF blueprint and libuv work
receipt. Its scoped configuration lease survives until the join; the
actual runtime/package admission is checked on both sides of the work.
The read-only SQLite/declaration observer is shared with Memory-provider
registration. A failed read or changed root admission returns a typed
refusal, not the last good observation. No declaration change alone
alters a facet binding or its pinned version.

Actual installed fixtures verify changes in persisted preferences and
newly installed declarations, a malformed manifest, replaced package
lease, recovery of subsequent reads, and live-versus-declared Memory
provider identity/version after actual attachment and retirement. Checked
Release/no-exceptions build, 70 focused pytest cases, four CTests, domain
mypy (132 files), formal inventory, generated module work relation, three
positive TLC models and seven expected mutant counterexamples all passed.
Two actual native-only lifetimes pass unsuppressed Memcheck with zero
definite/indirect/possible loss and zero access errors. Evidence:
`build/native-resident-cutover-direct/plugin-current-evidence/`.
No production activation or external traffic; the source release gate
still refuses 18 legacy construction/effect sites. This is a passive
configuration observation, not generic extension execution or whole
production graph parity.

### Actual Native Control catalogue at the physical channel mount

The independent resident now observes the exact committed native route
catalogue before transferring its owning text graph. Both the human
`/control` diagnostic and physical public command menu derive from the
same checked command declaration/mount/alias snapshot. Private
confirmation and quit commands are excluded from the public menu only;
the existing human command admission remains unchanged. Unmounted
domain commands are absent, rather than inferred by the language edge.

The detached name/description values travel through the registered
physical factory and the typed Portal opening contract (physical image
ABI 22) into the immutable provider binding. Invalid/duplicate rows
are refused. Telegram 0.3.13 publishes this exact menu through its
existing SDK presenter after authenticated startup; optional menu
publication failure is recorded and does not falsely indicate a
transport failure. No command payload, handler, model route, or
provider metadata reaches the model. No new state machine or
authorization route is introduced.

Actual installed and explicit-registry fixtures check exact command
names against mounted domains, optional cache-control presence, private
route omission, description parity with the actual /control output,
physical startup failure, and optional menu update failure with normal
dialogue continuing. Direct provider fixtures check invalid/duplicate
menu data and exact detached binding. Checked Release build, 10
initial Telegram regressions, 120 physical-provider/installed-language
regressions, 11 model/reset/cache physical regressions, seven focused
Dialogue cases, 27 legacy provider regressions, four native CTests,
domain mypy (132 files), formal inventory and the generated module
roster relation plus two positive TLC models and three expected
mutants all passed. The actual direct Native control Memcheck run
freed all blocks with zero errors. The installed Telegram model-control
fixture passed under unsuppressed Memcheck: three standard FDs,
zero indirect loss and no invalid access; its 240 definite and 1,584
possible bytes in six contexts match the prior independently recorded
installed Reset run in sizes and first nine stack frames. No
whole-process zero-leak claim or new suppression. The private wheel
0.3.13 passed artifact inspection and contains the exact source and
manifest.

Evidence: `build/native-resident-cutover-direct/control-menu-evidence/`.
This closes the cold physical command-menu projection, not generic
hot plugin control publication, interactive control-panel buttons or
the complete native execution/extension graph. Source gate still
refuses 18 legacy sites. No production traffic, activation or push.

### Actual Native interactive human Control panel

The common resident now derives /control button labels and typed
fixed commands from the same exact mounted declaration/route snapshot
as text help and the public command menu. A capable channel receives
only the detached presentation and opaque choices. The Control panel
is a distinct family of the existing one-use native menu authority;
the Jacquard PendingControl relation owns admission/retirement.
Exact human scope, family, revision, choice, current catalogue
generation and deadline are checked before consuming the permit.
The bound command must still resolve to the exact current mounted
route. The committed selection is consumed before it enters the
shared ordinary human control dispatcher (including Status, Model,
Log and the separately confirmed Reset workflow). No arbitrary
command arguments, callback authority or model-facing route were
added. As with the native Model menu the panel is a bounded transient
card, not the legacy persistent interaction store.

Physical image ABI 23 negotiates the panel independently of Model
menu capability. The provider queue refuses an ordinary event,
unnegotiated capability or a selection carrying input. Telegram
0.3.14 presents the opaque card, preserves exact chat/thread/actor
and message identity, and retires related physical keyboards.
Providers without that capability retain text-only help.

Actual Native physical fixtures inject foreign scope, old revision,
wrong choice, wrong family, replay and then valid Status, Log and
Reset-open selections. The actual installed Telegram fixture tests
wrong message/actor/thread/token and replay, panel replacement,
native Model-menu and Log entry, reset cancellation and subsequent
ordinary generation. The model wire contains no panel metadata.
The initial 143-case physical subsystem regression had 140 passes
and three obsolete fixture expectations: those fixtures used /control
to discard a domain draft while intentionally retaining its physical
card; /control now correctly replaces the card. They were changed
to use the existing non-card /log control to preserve their original
stale-domain test. The exact re-run passed all four affected
confirmation/menu/panel/reset cases. Eight focused Dialogue cases,
27 legacy provider cases and four Native CTests passed. Checked
Release/no-exceptions build and domain mypy (132 files) passed;
an extra provider-only mypy invocation reproduces exactly the same
eight pre-existing SDK attribute/cache-projection type findings on
the prior commit, without new findings or suppression.

Generated PendingControl/registry relations and 10 positive TLC
models plus 23 expected mutants pass, including the new panel
model and eight payload-guard mutants. Human resident phase
generation conformance and existing Model-menu safety TLC also
pass. Native control Memcheck frees all heap blocks with zero
errors. The actual installed panel fixture passes unsuppressed
Memcheck (three standard FDs, no invalid access or indirect loss);
six third-party import loss contexts have the same first nine
stack frames as the prior installed control-menu run, 240 definite
and 1,504 possible bytes (80 fewer possible bytes). This is not a
whole-process zero-leak claim. Private Telegram wheel 0.3.14
passes artifact inspection and exact payload comparison.

Evidence: build/native-resident-cutover-direct/control-panel-evidence/.
This closes the fixed interactive Native human panel, not the
generic hot extension control graph, model-facing Execution or
independent Bunshin. Source release gate still refuses 18 legacy
sites. No production traffic, activation or push.

### Selected Bunshin role checkpoint domain validation before plaintext release

The selected Native Manager checkpoint opener no longer calls either
legacy Python checkpoint validator. The version-2 Portal contract
authenticates the existing canonical v8 Fernet envelope under the
existing read-only key policy and validates the authenticated runtime
snapshot header before releasing any plaintext. The snapshot must
have exactly the schema/header and object-shaped modules envelope;
the six typed identity fields must equal the authenticated coroutine
identity. Canonical unsigned integer identities are checked
lexically (no coercion through bool/float/string); the existing
string or numeric schema-1 spellings are retained. Shape failure is
distinguished from an exact identity mismatch. Opaque coroutine and
module values are not materialized into a bounded numeric domain or
rewritten. The scoped native plaintext/fragments and decoded
mismatched identity temporary are cleansed on their owning exits.
The Python facade converts only the detached validated JSON receipt
and typed error. Native cold manager composition refuses an older
authentication-only ABI before catalog bootstrap.

The actual selected Manager and repository transaction views use
this validator; both portable validators are forbidden by the
composition fixture. An authenticated but mismatched runtime
snapshot fails before the actual checkpoint head/file publication
and leaves the session unchanged. Independent legacy v8 fixture
parity includes opaque large integers and Unicode. Direct and
Portal tests cover all six identity mismatches, missing/unknown
fields, invalid schema/module shapes, malformed identities, duplicate
nested members, error precedence, old image refusal and no plaintext
on failure. No worker sealing, execution, replay policy, scheduling,
authorization or sandbox capability was changed.

Final checked direct and full Portal Release rebuilds passed.
108 checkpoint/authentication regressions (including independent
legacy), 16 stopped-role history regressions, 22 ownership/import/port
checks, direct no-exceptions CTest, domain mypy (132 files) and
targeted native facade mypy passed without skips in the final runs.
Four direct actual Memcheck processes (valid, public mismatch,
snapshot mismatch, malformed snapshot) have zero definite,
indirect or possible loss and zero access errors, with three
standard FDs. This is a pure validation operation; no generated
state machine changes were introduced. Formal inventory passed.
Evidence: build/native-resident-cutover-direct/role-snapshot-evidence/.
This removes the selected Manager opening path's redundant Python
domain validation, not its entire repository or execution owner.
Source gate still refuses 18 legacy sites. No activation, push or
production traffic.

### Selected Native Manager Memory proposal source observer

The actual selected Manager now binds the versioned source-verification
contract before catalog/bootstrap, alongside the checkpoint reader. The
existing producer-verification RPC goes to this owner without reopening
the portable repository snapshot reader or choosing per-operation
compatibility. The explicit portable Manager retains its previous
predicate in a separate guard.

The Native owner observes exact workflow/task, optional epoch/node and
accepted-node facts from the fixed local schema-32 aggregate snapshot
store. Both observations are made within the same read-only SQLite
transaction. Unknown unrelated JSON members are opaque; only canonical
typed source fields participate. Noncanonical identifiers, missing or
malformed rows, stale/superseded/cancelled nodes, task/workflow/epoch
mismatches and unaccepted required nodes fail closed. The existing
archive-cutover marker, schema roster and exact physical directory/file
identity are checked before and after the observation. Missing storage
is not provisioned; a busy snapshot returns typed storage refusal
without retry. The cold root is bound once; no source-provided path or
execution operation is admitted. The RPC preserves its boolean result
and the facade logs typed storage/contract failure evidence without
private source contents.

Actual selected Manager RPC fixtures forbid the old Python snapshot
reader and verify changed committed state. Independent legacy canonical
source parity uses a separately backed-up private store. Additional
fixtures cover exact typed refusal, malformed input/row, missing store,
substituted symlink, pending and dangling cutover marker, unsupported
or ambiguous schema, busy rollback-journal storage and concurrent WAL
commits in which neither committed pair can validly authorize a source.
This is a read-only point-in-time observation, not commit authorization,
a change to role execution, or a replacement of the common resident's
unbound-producer refusal.

Checked direct no-exceptions and full Portal Release builds passed.
The final 28 dedicated source cases, 83 combined Native source/checkpoint
cases, 106 related Memory-review/checkpoint cases (one intentionally
portable-only skip of a Native assertion), 22 import/ownership/port
checks and direct CTest passed. The new source contract participates
in domain mypy, now 133 files. Five actual standalone Memcheck processes
(valid, mismatch, missing node, pending cutover, malformed row) show
zero definite/indirect/possible loss, zero errors and only three standard
FDs. No new lifecycle machine was introduced; formal inventory passed.
Evidence: build/native-resident-cutover-direct/role-memory-source-evidence/.
Source gate still refuses 18 legacy sites. No activation, push or
external traffic.

### Actual installed human Review uses the producer-owned Native source observer

The actual independent Resident no longer asks a selected L3 provider to
validate Bunshin source lineage. A separately scoped, read-only physical
operation is available only for the exact enabled, non-removal-pending
first-party Bunshin declaration admitted at cold composition. The
stored source kind must be Bunshin; no source selects a module, path,
transport or RPC method. The operation stays on the existing joined FF
review worker and the language image/root remain owned until its receipt.

The coordinator retains its existing human approval, batch binding and
receipt reconciliation before it calls the original producer. The
physical Portal facet passes the exact stored JSON to the existing local
Manager connection using the fixed v1 observation contract. The actual
selected Manager returns typed results from its already-bound Native
source guard; wide opaque JSON values remain strings across msgpack.
An absent sidecar, stale source, unknown kind, unavailable/old contract
or malformed receipt refuses submission. No start, discovery, retry,
portable predicate, direct database access from the common Resident, or
change to execution/worker permissions was introduced. A valid source
observation alone cannot authorize a commit. The existing legacy falsifiable
boolean verifier is unchanged. Physical language ABI is now 24; old
images cannot satisfy the new owning interface. This is a cold-declared
facet, not evidence of a live Manager mount or general hot plugin authority.

The actual no-exceptions standalone build and physical image rebuilt.
The previously verified unchanged Native producer image was reused.
All 34 focused producer tests passed, including six actual local
Manager IPC cases without starting its scheduler. Five actual private
installed-resident cases cover valid, stale, unbound, disabled and
wrong-kind sources; only a real human submit on an admitted source
contacts the producer, only the valid observation permits the existing
L3 review commit, and no model provider is called. Combined related
regression: 83 passed; 22 import/ownership/port tests passed; three
direct native CTests passed; domain mypy 134 files clean. Formal
inventory passed; no transition topology changed, so this is not a new
TLC proof. Evidence: build/native-resident-cutover-direct/review-source-evidence/.
The remaining full-production source gate is unchanged (18 legacy
construction/effect sites). No activation, push or production traffic.

### One checkpoint authentication contract for the stopped role history observer

The actual native offline endpoint guard and the selected Manager opener
now use the same v8 public-envelope admission and authenticated private
snapshot validation. The stopped observer retains one scoped read-only
derived key across admitted heads; an empty store still does not create
or resolve key material. SQLite head identity must equal the exact
admitted logical-coroutine identity before publication of route evidence.
Authentication and malformed-header/snapshot diagnostics remain distinct.
The Portal receipt and on-disk v8 format have not changed.

After authentication, the read-only observer projects only the selected
Memory history and the coroutine's preferred endpoint field. Opaque other
coroutine fields, module records, and unrelated Memory payload fields and
public metrics do not have to fit the Native wire numeric domain. The
shared contract's numeric and string spellings of runtime-snapshot schema
1 both work. The actual semantic message/replay/effort checks are retained;
no stored route is silently dropped. Plaintext lexical fragments remain
scoped and cleansed, and failures publish no partial binding result.
No runtime worker, permission, publication or endpoint mutation policy
was changed.

The independent stopped-runtime fixture suite now has 23 cases, including
seven new contract fixtures; valid wide opaque values and the numeric
schema spelling match the pinned Python route-conflict oracle, while
noncanonical sequence, mismatched SQLite head, and malformed or mismatched
authenticated snapshots fail closed without any disk or config changes.
49 related actual endpoint CLI cases and three direct CTests passed.
All seven new actual offline processes ran under Memcheck with no definite,
indirect or possible losses, no errors, and three standard FDs at exit.
Formal inventory passed; no state topology changed.
Evidence: build/native-resident-cutover-direct/role-history-contract-evidence/.
The direct Release no-exceptions executable and the full Portal extension
both rebuilt successfully. The newly rebuilt producer/Manager image
passed 93 focused authentication, source and legacy checkpoint cases.
The original source gate still refuses 18 legacy construction/effect
sites; no activation, push or external provider requests.

### Selected Manager public checkpoint validation uses the same Native owner

The version-3 checkpoint Portal contract adds a keyless public-header
admission operation to the existing authenticated opener. It returns
only a typed status/field and no plaintext. Both older images are
rejected before Manager catalog/bootstrap. The existing v8 file format,
authenticated snapshot validation, purpose-separated key and Portal
authentication receipt are unchanged.

The cold-selected Manager now passes one checkpoint owner through its
repository/store and transaction views. SQLite selected-head reads and
legacy current-file reads submit original JSON lexemes before Python
materialization, with no portable public validator or per-operation
backend selection. The same public admission handles input envelopes
at existing publication and retired-checkpoint data boundaries. This
refuses duplicate keys at any depth, noncanonical routing identities
and malformed headers before any checkpoint publication; unknown
public metrics remain opaque and retain their original numeric domain.
Public admission is not evidence of authenticated ciphertext. The
already-existing private authentication, durable sequence/fencing and
human interaction checks retain their original responsibilities and
ordering. Existing file/SQLite persistence custody, worker code, role
execution and authorization were not converted. The explicit portable
codec is retained for legacy callers.

The actual v3 full Portal image and standalone no-exceptions Release
executable both rebuilt successfully. 104 related Native and portable
checkpoint/source tests passed, including a keyless detached-header
fixture, eight original-record cases across both storage sources, and
actual private selected Manager publication with an ambiguous incoming
record refused, a valid successor selected and an exact replay retained
while the portable validators are forbidden. Additionally 16 focused
portable lifecycle, five installed physical human review, 23 stopped
role history and 22 ownership/port/import cases passed; three direct
CTest cases passed. Domain mypy now covers 136 files including both
checkpoint facade contracts, and formal inventory passed. No state
topology or execution permissions changed. Evidence:
build/native-resident-cutover-direct/role-header-owner-evidence/.
The complete production cutover gate remains refused at 18 old
construction/effect sites. No deployment, push or external traffic.

### Selected Manager Native current-checkpoint physical file custody

The actual selected Manager uses the version-4 checkpoint owner for
physical reads and publication of the fixed
`data/bunshin/checkpoints/<session>/current.json` record. Both are
separate typed Portal operations; there is no arbitrary destination
or general file access API. The C++ reader observes bounded regular
files through scoped descriptor-relative, no-follow opens, checks the
named inode and observation fingerprint, and admits the original
canonical v8 header and exact session identity before returning the
encrypted JSON. A missing record is distinct from a malformed,
substituted or unreadable record. Reads do not provision directories
or keys. Dot and dot-dot session components are refused in both
selected and explicit portable path construction.

The existing Manager transaction still owns session identity, fencing,
sequence admission and authenticated checkpoint publication. C++ owns
only the already-admitted physical current-file effect: private
temporary record, fd write, file fsync, close, same-directory atomic
replace and directory fsync. Nonregular/symlink destinations are
refused. Receipts preserve I/O stage, system error, retained cleanup
error and not-applied/committed/unknown extent. A failed directory sync
after rename cannot be reported as successful publication. The legacy
file representation is preserved byte-for-byte for canonical fixtures.
No automatic retry or compatibility implementation was added. SQLite
selected heads, attempt input-file materialization, terminal file
inventory/retirement and worker storage remain at existing boundaries;
no worker execution, workflow or authorization rule changed.

The final actual direct no-exceptions Release and full v4 Portal
image rebuilt coherently. 116 Native/current-file/legacy checkpoint
and source cases passed. The selected storage publication fixture
forbids the portable public/private validators and Python current-file
reader/writer, and verifies refused malformed incoming record, valid
successor and exact replay. Direct cases include missing, nonregular,
symlink, wrong session, dot components and malformed header; one real
limited-write fault leaves the previous record unchanged and removes
the temporary. Committed success, no key creation and native/facade
error extent parity are exercised; a post-rename sync fault was not
injected this round. An additional 16 focused portable lifecycle,
five installed physical human-review, 23 offline history, 22
ownership/import/port cases and three direct CTests passed. Mypy
(136 files) and formal inventory passed without topology changes.
Seventeen actual direct Memcheck processes show zero definite,
indirect or possible losses, zero errors and three standard FDs.
Evidence: build/native-resident-cutover-direct/role-current-file-evidence/.
Full production source acceptance remains refused at 18 legacy
construction/effect sites. No activation, external traffic or push.
