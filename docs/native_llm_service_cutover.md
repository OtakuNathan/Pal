# Native LLM Service cutover

Scope: replace the LLM domain owner, not the surrounding Pal skeleton.
Keep the established Python facade until its caller is migrated; keep the
portable implementation as an independent behavioral oracle. The native
model FF lane and its typed Portal contract are the composition boundary.
The shape, model-specific policy and hook image interfaces remain unchanged.
No provider I/O is needed for the configuration acceptance below.

## Domain milestones

| Milestone | Owner acceptance |
| --- | --- |
| Selection and settings | Admitted endpoint and effective effort on the native lane; durable CAS/effort commits publish there; complete the generated selection transaction and eliminate its Python effect orchestration. |
| Endpoint lifecycle | Bind and refresh one immutable configuration generation; preserve stale generation rejection and model image policy, retire at the existing boundary. |
| Read-only preparation | Typed preflight, switch advice and budgets, consuming semantic IR/history pins. Owner-only metadata is not wire input. Preserve actual replay/shape/limit constraints. |
| Generation and compact | One service-level operation for each logical request, with existing native policy, cache strategy, lifecycle and explicit failure/submission extents. |
| Facade cutover | Existing callers use the typed Service; portable runtime remains solely the explicit legacy implementation. |
| Acceptance | Compare observable behavior with the independent Python runtime and run actual shape fixtures, model/think changes, compact and failure recovery in a private runtime. |

## First ownership boundary: admitted selection and effective effort

The C++ model lane now has a passive `SelectionService` record.
`SelectionCapture` reads the configured active ID, keeps the admitted ID
stable after first initialization, resolves active effort before inventory
effort and only installs the complete effort snapshot. The reply preserves
catalogue order. A failed later entry leaves earlier committed default
repairs durable, and updates the observed configuration without publishing
a partial effective-effort snapshot. An empty/missing active selection does
not pick a fallback endpoint.

`SelectionCommand` travels through `ModelHostPort` and the existing FF lane,
with value-only inputs and typed storage status/extent, optional detached
selection view, rejected declaration and ordered levels. `LLMRuntime`
reads back this view rather than independently deciding whether an observed
setting changes the admitted selection. Strict native mode requires this
contract when using the native settings repository. Plugin raw setting
writes are still observations, not selection handoffs.

The authorized durable model CAS and active-effort write now publish the
native view in the same owner operation after the storage commit. A stale
CAS or failed write leaves the admitted native view unchanged; there is no
second RPC to install the successfully committed view. Existing portable
settings and legacy direct setters retain their separate semantics.

This does **not** yet eliminate the Python `LLMRuntime` or the selection
effect orchestration: generation pin/configuration digest, explicit access
settlement, keepalive and transport retirement are still driven by the
facade using the existing Jacquard `ModelSelectionCommit` relation.
The next step is to consolidate the complete selection transaction at the
domain service boundary, not to optimize snapshot construction. The new
record is passive data, not a second lifecycle machine.

### Focused acceptance (private offline build)

- Built the actual model host and CPython Portal binding with model lane
  exceptions disabled (`PAL_NATIVE_MODEL_NOEXCEPT=ON`).
- 55 pytest passed, no skips: `test_native_selection_service.py`,
  `test_native_effort_batch.py`, `test_native_model_settings.py`, and
  `test_model_switch.py`. The independent portable SQLite differential
  cases cover missing/unknown/known initial selections, external settings
  changes, active/inactive effort writes and explicit model selection.
  Additional native fault fixtures cover stale CAS, transaction rollback,
  failed effort write and durable state publication.
- Contract mypy: 120 source files, no issues.
- Re-emitted `ModelSelectionCommitPhase` from the pinned Jacquard DSL and
  checked generated relation conformance. TLC passed both the phase and
  `ModelSelectionCommitSafety` checks using the pinned jar. The model has
  not been changed; it does not prove SQLite payload/effect guards.
- Remaining: complete service transaction ownership, generation/compact,
  full end-to-end differential, Valgrind and resident qualification.
  No live activation, performance claim or full service completion.

## Native selection transaction

The native-model + native-settings profile now uses a typed pair of
ModelHostPort operations: prepare and finish. Preparation is a single
FF-lane transaction: compare the observed source and current durable
source, invoke the existing selected model image's explicit access
operation, retire the native keepalive account and retained carrier,
then retire non-selected model transports. The existing generated
`ModelSelectionCommit` ledger admits each transition. A one-use ticket
is returned only after the retirement receipt; a second selection cannot
replace the pending one.

Finish consumes the exact ticket plus the current configuration identity
and generation from the catalogue facade. It authorizes the existing
generated relation, performs the SQLite CAS and installs the native
selection view before returning. Stale identity, stale durable source,
failed storage, or explicit abort settles the pending transaction without
publishing an uncommitted view. Partial effects remain in the receipt.
The previous independent selection-publication CAS command has been
removed from the public settings query; the host transaction alone calls
the durable commit-and-publish operation.

Python still supplies the immutable endpoint configuration and the fresh
configuration identity; it invalidates its compatibility keepalive
observer and maintains any explicitly injected facade transport lifecycle.
The existing binding fence prevents the observer from publishing a
concurrent stale anchor and serializes endpoint refresh with the facade
selection call. This is temporary Python boundary work, not a second
native selection authority. The legacy settings fixture retains its
separate path, rather than silently falling back from the native service.

No native provider request is submitted by the ordinary API-key selection
fixture. The image-specific access operation and its receipts retain their
existing contracts; the transaction does not introduce a new authentication
protocol or provider strategy.

Focused validation on the final private build: **108 pytest passed**,
no skips, covering model switch, actual native settings/selection,
independent Python differential and cache/keepalive account tests.
Added tests refuse stale selection before access, reject an in-flight
second selection and invalid ticket, reject stale endpoint generation
and out-of-band SQLite changes, preserve partial retirement receipts,
abort on observer failure, rollback failed durable writes and accept the
next selection after abort. They also prove the actual native economic
account is cleared by successful preparation, not by stale refusal.
The actual choice path is guarded against invoking Python access,
retirement, keepalive or the old selection ledger. Mypy: 120 files clean.
Native model host built with `-fno-exceptions` and checked Lease.
Jacquard relation conformance plus actual TLC on the selection phase and
safety model passed again. No full LLM service or resident qualification
claim yet; next milestone is endpoint lifecycle/configuration generation.

## Native endpoint configuration publication

The model owner now maintains an immutable admitted configuration directory
and its monotonic generation independently of Python. The typed candidate
contains exact endpoint/configuration identity, replay origin, model-image
effort policy facts and declared effort vocabulary. On refresh, the native
owner rejects stale generations, duplicates and replay-affecting replacements
before effects. Compatible replacement clears the native keepalive account
and retained carrier, retires transports and retains the exact new live
endpoint set on the FF lane, then publishes the new catalogue generation.
Selection preparation and final authorized commit also require an exact
match against the native directory, rather than relying on two caller
supplied copies of a generation. The candidate/receipt and single occupied
in-flight slot add no independent persistent phase state machine; the actual
transport retirement and selection lifecycles use the existing machinery.

The strict native settings facade now only stages validated endpoint DTOs
and the loaded image descriptor, consumes the native catalogue receipt and
rebuilds its local cold binding observers. It no longer performs the native
refresh/retirement/retention calls itself, and `cache_profile_generation`
is readback from the native owner. Portable settings retain their independent
oracle. Native request mount and policy admission still require the next
service-level integration; no claim that the Python route compiler has
already been eliminated.

Focused acceptance on the actual exception-disabled Model Host (SONAME 92):
**143 pytest passed**, no skips, including actual native settings, catalog
refresh parity against portable SQLite-backed runtime, model-selection and
cache account regressions. The existing independent strategy-image loopback
test was also extended to real native settings: actual generation, compatible
SO strategy refresh and replay-contract refusal without a core restart
passed for both settings profiles. Contract mypy: 120 files clean. No new
unreviewed dynamic access in the modified selection/catalog refresh scope;
the repository-wide inventory still has pre-existing unreviewed sites.
Selection lifecycle DSL and TLC relations are unchanged from the previous
verified commit. No live activation or performance claim.
