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

## Trusted model view versus owner-only message annotations

The local-field allowlist no longer controls native preparation. At the
trusted History/IR-to-model boundary arbitrary owner annotations are
retained on the original record, but only the actual semantic aliases
(committed item evidence, private recovery replay, and the typed effort
and continuity controls) reach the wire view. This is also applied to
native immutable history projections and the retained measured suffix
used by count/generation. The raw shape ABI still refuses unsupported
wire metadata; this change is not a relaxation of unknown provider
features. Claimed tool-context identities, artifact role, generated
closure structure, actual effort controls, replay lineage and private
recovery markers retain explicit validation. The model view does not
create authority from arbitrary provenance flags.

The native IR view layout changed, so the IR SONAME is 31, model host
SONAME 93 and model image ABI is 90 (with existing exception/Lease flags).
Rebuilt all four actual shape images and model/strategy assembly images
against their matching header and ABI. No new lifecycle state machine.

Acceptance: 290 tests passed in the broad focused strict model, switch,
native history and four-shape L/R projection run; the sole failure was a
legacy test that expected arbitrary local metadata to reject a native
projection. Replaced that expectation with two cases (generic owner
metadata accepted, actual invalid wire recovery marker refused), both
passed in the subsequent focused run. Actual four-shape recorded image
corpus: 110 passed; retained provider count regression: 1 passed; native
exception-disabled shape validation CTest passed; mypy 120 files clean.
Tests cover byte-identical wire and budget after owner annotations,
retention of the original history record, no materialization of the
frozen history, raw/untrusted metadata refusal, and genuine invalid
semantic controls. The Python compatibility route still examines real
message/shape features; the next request-preparation milestone must
move those checks into the bound native service, not delete the checks.

## Native request/history semantic admission

Strict native request preparation now sends detached bound-model capability
facts on the typed replay guard, and the native budget owner applies the
actual effective policy and history admission in the same preparation
operation. It derives semantic facts on its sealed native message segments,
aggregates stable facts without materializing L in Python, and checks
message closure/scope, user vision, reasoning, effort, authored identities,
private recovery replay and exact replay binding. Effective request
instructions, thinking controls and tool choice are also checked. Genuine
refusals retain a typed request/history code and a specific safe diagnostic.
Generic local annotations do not contribute to these decisions.

The strict preparation and retained generation paths no longer call the
Python compatibility message/request scanner, and strict generation plans
do not build a portable projection. The legacy inspection/pilot remains
available as an independent oracle. Endpoint/profile capability selection
and the actual shape encoder remain separate; this milestone does not
claim to have removed all Python endpoint or generation orchestration.

Read-only switch assessment feeds the same native facts to both history
and fixed prompt. History mismatch becomes Compact advice; fixed semantic
refusal remains an error. Ordinary preparation cannot use a read-only
advice receipt or disable lineage admission by disabling replay payload
validation.

Actual exception-disabled model-host build (SONAME 94), native budget book
CTest and **155 pytest passed**, no skips, including native history admission,
strict model, switch, vision, Anthropic scope, initial counts, shape policy
and output recovery. New native settings cases fence Python semantic scanning
and exercise both preflight and actual loopback generation; incompatible
native L, invalid private replay, unbound reasoning, authored identity and
tool choice refusals happen before provider I/O. Mypy 120 files clean. No
new state machine; existing model/stream lifecycle is unchanged.

## Strict endpoint policy owned by the selected model image

The model binding query has an explicit strict-endpoint mode and a
credential reference (identity only, not secret material). The built-in
images now reject unsupported endpoint capability keys and invalid
access/continuation combinations in that mode. The ChatGPT and Gemini
assembly implementations explicitly admit their own continuation/access
mechanisms; a generic image cannot acquire them from a Python flag.
Non-strict queries remain a separate legacy comparison surface. A custom
model image can declare and implement its own precise descriptor contract
without editing a resident capability list.

Strict generation, preflight, budget and native auxiliary paths now use
the bound image's policy plus the native semantic guard, not
`NativeRouteAdmission.select` or the compatibility request admission.
The strict binding converts the actual continuation scope through its
typed generation-context contract. Legacy inspection and pilot remain
separate. The cold inventory/selection queries do not run response hooks:
they still permit the previously supported cold selection of an endpoint
whose hook is unavailable for its chosen shape, but actual generation
refuses it explicitly. In particular, DeepSeek's native hook is currently
certified only for Anthropic Messages; no default-assembly generation
fallback was introduced for its unsupported Completion hook.

Model image ABI 91 and model host SONAME 95; rebuilt all four actual
shape images, built-in assemblies and fixture strategy images. Fixed the
standalone model-host driver's missing SQLite and selection/control
dependencies so its authorization fixture is not skipped.
Broad focused regression: 478 passed, one test-fixture NameError fixed
and the exact target re-run passed. Separate actual API-key and four
recorded shape-image tests: 128 passed, no skips. Tests fence the
compatibility router entirely during strict preflight/generation and
native switch advice, verify native image capability refusal and preserve
the configuration generation after a refused refresh. Mypy 120 files
clean. No new lifecycle machine or live activation. Native replay/query
binding and the final service-level policy/budget/compact orchestration
remain open.

### Catalogue-issued request/replay authority

The configuration publication now includes the replay descriptor (target,
origin, accepted bindings, historical aliases and effort vocabulary).
The host lane issues the immutable replay guard bound to its own incarnation,
catalogue generation, endpoint ID and configuration digest. Generation and
switch advice reuse this guard instead of reassembling it through the
legacy Python pin factory. The catalogue must agree with the selected image's
effort-update capability. A pending catalogue publication or a stale/foreign
guard refuses budget measurement. This is a typed `stale_catalog` receipt,
not a history incompatibility or a request to compact.

Successful native budget preparation carries the catalogue binding in
retained generation and count seeds. The FF owner checks it again before
mount, projection and submission. Retained compact source/count/submit
openings use the same check, as does creation of a compact attempt. In-flight
operations are not resubmitted. Explicit standalone fixture APIs without a
catalogue remain available for the independent oracle and driver tests.
This is an admission invariant, not a new lifecycle state machine.

Host SONAME 96; actual resident and exception-disabled budget driver rebuilt.
Focused regression: 93 passed without skips, including real native catalogue
refresh, foreign and stale guard rejection, stale count and generation
refusal with `not_submitted`, model switch, and a strict runtime fixture
that fences the old replay-pin factory. Native budget driver passed and
mypy checked 120 files. The higher-level request compiler and orchestration
are still migration targets; this is not a whole-service cutover.
Additional focused regression: 195 passed, no skips, covering native compact
checkpoint/install/restriction/policy, output recovery, effort settings,
Gemini continuation, DeepSeek hook and Anthropic keepalive host.

### Catalogue-owned generation strategy compilation

The native catalogue now captures the output ceiling, default reasoning
context, declared and image-allowed effort vocabulary, and default effort
when configuration is published. The production compiler consumes only
endpoint identity/digest/generation and a detached authored policy/turn
selection. The host FF lane compiles the effective strategy against its
own catalogue and resolves the configured effort through its own settings
store when an explicit/turn-snapshot value is absent. Default repair remains
ordered exactly as in the portable path, with storage extent kept in the
receipt. Read-only advice does not persist; an explicit staged plugin
settings transaction contributes its staged selection without opening a
hidden independent commit. Recovery's previously authorized output ceiling
is a distinct input, not a modified endpoint identity.

The old raw standalone policy compiler remains an independent fixture
surface, not a production fallback. Four-shape portable/native differential
tests fence the former Python compiler, effort read and declaration query,
cover configured/explicit/lowest effort, invalid snapshots, manual budgets,
reasoning context, authorized ceilings, default repair, staged settings, and
generation refresh. Native catalogue rejects a stale generation before
compilation. No new lifecycle machine; existing FF owner dispatch.

Host SONAME 97; actual resident and exception-disabled budget driver built.
Focused 97 passed, additional 362 passed (some overlapping), no skips;
budget driver and mypy 120 source files passed. The Python facade still
assembles request-level cache snapshots, invokes budget/count and
orchestrates the final preparation; those remain migration scope.

### Catalogue-owned budget limits

Production request preparation now passes only the runtime safety margin,
permission to verify by count, and the compact intent. The model host binds
the physical window, provider maximum, standard-price limit, watermark and
count support to the admitted catalogue generation. Reserved output comes
from the measured native IR policy, not a second facade-provided value.
The same native resolved limits feed the constexpr FF budget policy, count
seed, compact source/successor and output-recovery facts. Raw standalone
budget limits remain an explicit independent fixture surface.

Host SONAME 98. The production catalogue and legacy count fixture both
exercise synchronous/poll paths, optional provider failure and required
count failure against the portable oracle. A direct host fixture verifies
that catalogue budget requires an owner-issued guard, produces identical
budget terms to the standalone fixture, rejects old retained count and
generation openings and observes new window/price values after publication.

Focused 99 passed without skips; mypy 120 files and exception-disabled
budget driver passed. Additional recovery/compact/auxiliary run initially
had two standalone failures at registry publication from an old auxiliary
driver; rebuilt that exact driver and reran its full suite: 44 passed,
8 intended skips (compact is specific to Responses). No deployment.

### Native catalogue history admission pin

At catalogue publication the bound model/image descriptor contributes its
semantic history-admission facts. The owner-issued replay pin retains the
facts alongside the endpoint identity and generation. The production
request compiler selects whether to apply the catalogue history facts,
rather than rebuilding the capability flags during each request. Native
Portal conversion refuses attempts to substitute detached history facts
for a catalogue pin that owns them. Standalone fixtures still accept
their own detached flags; read-only switch preparation, followed by
native history and fixed-prompt assessment, remains a separate explicit
operation.

Host SONAME 99, actual resident and exception-disabled native budget
driver built. 103 focused tests passed with no skips, including a fence
against the old per-request Python history-facts builder and refusal of
substituted flags. Added actual-settings/catalogue coverage to the switch
advice fixture: both native settings and standalone settings cases pass;
cross-model replay requires Compact, invalid fixed input fails, and no
settings are changed or requests submitted. Mypy 120 files clean. No
deployment and no new state machine.

### Combined catalogue request admission

Generation strategy compilation now returns its replay pin from the same
native FF owner turn. The selected image's effort update descriptor and
catalogue identity are validated before the policy is resolved or settings
are repaired. A successful retained-policy receipt must contain a valid
replay pin; refusal cannot contain one. Strict request compilation uses
that exact guard during budget preparation instead of a second catalogue
query. Read-only switch assessment retains the guard from its preliminary
compilation, enables semantic history checking on that same generation,
and never acquires a new guard to reinterpret the earlier result.

Host SONAME 100, actual resident and exception-disabled budget driver
built. Focused 104 tests passed, no skips, including real strict preflight,
generation and switch fixtures fencing the separate catalogue replay
query, four-shape policy/settings parity, stale/foreign retained request
refusals, and count failures. Mypy 120 files clean. No new state machine,
deployment or microbenchmark work.

### Compound native request preparation

The production catalogue facade now submits one typed preparation command:
authored policy inputs, the native L/R/tool surface, boundary identity,
verification intent and optional compact-attempt intent. On one FF owner
turn the catalogue compiles the effective policy, issues its replay pin,
attaches the effective settings directly to native IR, applies semantic
admission and runs the existing constexpr budget policy. The same owner
creates count/generation/usage seeds and, where requested, the generated
compact machine's attempt. It returns detached presentation values and
opaque owning receipts; Python creates the public effective-request view
and binds those receipts to that object without serializing it back into
a second native budget operation. An unresolved authored surface cannot
be consumed through the separate standalone budget API.

Native count effects and initial count settlement still use the existing
FF stream owner. The Python public facade adapts those receipts; final
generation/recovery/compact orchestration is still migration scope.
Strict preflight, generation and switch advice fixtures fence the old
separate policy/replay/budget methods. Actual strict compact fixtures
exercise the compound preparation through loopback provider count,
compact and successor, with and without pending input, matching exact
portable wire requests and replay contents. Each isolated implementation
must attest its own adapter revision in the marker.

Host SONAME 101. Focused 106 passed, no skips; additional recovery,
compaction and auxiliary suite 80 passed with 8 intended skips
(Responses-only compact). Actual native exception-disabled budget driver
and mypy 120 files passed. No new lifecycle machine or deployment.

### Native single-endpoint route selection

The published native catalogue and committed selection owner now resolve the
one endpoint for a generation or metadata query, including explicit
preference and vision eligibility. The selection owner supplies the active
identity by value; a Python readback field cannot redirect a request.
A missing preference/active endpoint or image-ineligible endpoint yields
the same empty selection as the portable oracle. Legacy fallback flags
remain accepted but cannot introduce an implicit second route. Catalogue
refresh generations and pending publication are checked on the owner
lane; a returned endpoint missing from the facade snapshot is a stale
error, not a silent fallback.

Host SONAME 102. Focused 125 tests passed, no skips, including native
selection/settings versus independent portable storage, missing/explicit
preferences, vision filtering, ignored fallback flags, facade readback
drift, catalogue generation refresh, model switch and native count/compact
preparation. Native exception-disabled budget driver and mypy 120 files
passed. No new state machine or deployment.

### Native final budget admission verdict

The constexpr budget plan now produces detached final admission advice for
local measurement; a pending provider count retains its original generation
target and reserved-output basis in the count seed and produces the advice
only when settled. The owner computes the compact verdict with the complete
wide conservative estimate, including optional-count failure evidence.
Required count failure or cancellation remains a refusal. The compound
catalogue facade requires this native final verdict, uses it in preflight,
and uses the native generation compact advice without re-deriving the
physical/target limit in Python. The historical difference between the
verified preflight target and the unadjusted generation advice is preserved
for portable behavior parity.

Host SONAME 103. Focused 107 passed, no skips; additional 98 passed,
8 intended Responses-only skips (some overlapping). Actual strict
generation fixture checks synchronous and streamed compact-required
results, preflight and reserved output against portable behavior while
fencing Python target recomputation and provider I/O. Exception-disabled
budget driver and mypy 120 files passed. No new state machine or deployment.

### Native terminal usage-boundary publication

Catalogue-prepared usage prefixes retain the host incarnation and exact
catalogue generation/digest. The production facade contributes the
retained prefix and sealed native terminal response, not a reconstructed
boundary identity or Python-computed token total. On the owner lane,
native publication checks exact normalized usage fields, response count,
finish reason, anomaly and counter range, then publishes the boundary
using the original catalogue identity. Ineligible terminal evidence is
a successful no-publication receipt; a stale catalogue binding is a typed
advisory refusal, never a fabricated boundary or a second provider failure.

Host SONAME 104. Eight new actual four-shape native/portable generation
fixtures verify reported and absent usage, the next request's usage-delta
baseline and old-generation publication refusal. The broader focused
suite produced 183 passes and one old standalone fixture still invoking
the now-instance replay helper as a static method. Updated that fixture
to exercise the actual independent portable runtime; its complete budget
suite then passed 29 tests. Exception-disabled budget driver and mypy
120 files passed. No new lifecycle machine or deployment.

## Recovery policy belongs to the admitted configuration

The native-settings profile publishes the normalized output-recovery rules
(enabled, endpoint default, upper limit and continuation count) with the
endpoint catalogue. The FF model lane captures these rules in the existing
immutable recovery measurement for the admitted generation. A LENGTH
terminal transfers that measurement to the generation binding. The native
transaction uses the retained request's actual output limit and the captured
rules, not a fresh endpoint configuration lookup.

The Python facade supplies only the existing request's explicit recovery
intent and optional authorized output ceiling. A catalogue-bound generation
rejects the old caller-supplied complete policy tuple. Detached legacy
fixtures and the explicit portable runtime retain their original contract.
This change does not add a lifecycle state machine; the existing Jacquard
recovery transaction and budget relations are unchanged. The policy value
lives in the existing recovery allocation rather than enlarging the inline
FF invocation slot. The host ABI is 105; no shape image ABI change.

Focused private acceptance: built the resident binding and native model host
with the exception-disabled model configuration. The output recovery suite
passed 42 tests, including eight real strict catalogue generation cases
compared against the independent portable runtime via loopback provider
fixtures (disabled, escalation, continuation, committed, empty, partial tool,
default continuation configuration, and explicit request enable). These
compare terminal status, text, usage, provider response and attempt counts;
the native path is fenced from the previous Python recovery-policy
configuration assembly and dynamic default-attempt lookup. The exception-
disabled budget-book CTest and contract mypy (120 source files) also passed.
The adjacent catalogue, history admission, initial budget, model switch,
selection service and strict model suites passed 111 additional tests.

This moves recovery configuration authority but not the entire logical
generation: the facade still dispatches recovery probe, submit, transform,
and merge actions and mirrors observer payloads. The next service-level
step must remove that effect loop from the native profile. Full service
acceptance and live activation remain pending.

## Recovery effect owner

The native catalogue profile now opens one `HostRecoveryProgram` on the FF
model lane, consuming the exact physically joined LENGTH binding. A
capacity-bounded unique owner entry holds the existing Jacquard
`recovery::Transaction` and retained generation. The facade no longer
interprets its action enum or issues budget-admission, sanitize or merge
commands. The owner drives these operations through the pinned shape and
native budget mechanism, including local and provider-count verdicts,
continuation identity, discarded escalation and final merge.

The typed Portal surface exposes only the next observable carrier (a
physical count), a once-issued native generation permit with the exact
observer facts, a joined result, or a typed failure. Poll count draining
and generation publication remain at the existing interpreter observation
boundary so cancellation, cache projections and physical-attempt accounting
continue to follow the existing public contract; they are not independent
recovery policy owners. The owner checks the exact count ticket and
generation response identity on return. Early advance/abort cannot assert
that an outstanding physical carrier joined. Owner retirement is explicit,
and cleanup failures preserve the primary error. No new state machine was
introduced; the program uses the existing transaction and budget generated
phases, with `busy` only an outstanding FF invocation guard. Host ABI 106;
the shape image ABI is unchanged.

Formal verification: re-emitted both recovery Jacquard phase relations
from the pinned DSL and verified exact generated TLA+/CFG conformance.
TLC using the approved jar passed ModelRecoveryTransactionPhase,
ModelRecoveryTransactionSafety, ModelRecoveryBudgetPhase,
ModelRecoveryBudgetSafety and ModelRecoveryBindingSafety. Those models
prove their declared bounded topology and safety properties, not arbitrary
C++ payload guards.

Private offline acceptance: the final exception-disabled host and resident
binding built successfully. 107 focused pytest passed (48 recovery, plus
catalogue, initial budget and strict model); contract mypy passed 120 source
files and the native budget-book CTest passed. The strict catalogue
fixtures fence off the old transaction/probe/finish/transform Python
methods, preserve eight independent Python terminal comparisons, and cover
provider count admission/refusal/conservative failure, cancellation with a
live count, premature resume and abort refusal, stale program identity,
retired-generation pin retention and explicit/hybrid cache observer
identities. The premature-operation tests inspect the typed private
diagnostic rather than the intentionally redacted public error message.

Remaining: the Python facade still mirrors the native candidate for
physical generation observer functions and invokes the physical generation
adapter; the initial logical generation and compact observer/settlement
ownership also remain open. Neither full LLM Service completion nor live
activation is claimed.

## Compact description and catalogue-bound completion

The strict catalogue profile now submits source and optional pending
description inputs to one FF model-owner operation. It drives both
shape descriptions in the existing CompactAdmission sequence and
returns only submission readiness or typed refusal. Python no longer
issues the individual description operations. The two projections use
detached retained prefix pins, not two mutable L publications under one
scope: publishing pending before consuming source would stale the source's
left token. The provider compact/count observer and attempt accounting
remain at their existing boundary; no additional provider submission is
introduced.

The compact attempt retains its original native catalogue owner,
generation, endpoint and digest. Source/pending count, description,
submission and successor measurement must agree with that identity.
At final replay publication the model lane validates the original native
catalogue, rather than trusting the facade's adapter-object identity
comparison. The portable adapter comparison remains for non-catalogue
fixtures. Stale configuration before description refuses without compact
submission; stale configuration after the joined successor count refuses
publication without retrying the already submitted compact operation.
The host ABI is 107, unchanged shape ABI. No new state machine was added.

Verification: actual exception-disabled native model host and resident
binding built. 138 tests passed across catalogue service, native response
route, strict model and portable model-compaction strategy suites. The
expanded final catalogue fixture passed eight cases (source only and
pending; plain and native frozen history against independent portable
wire/replay behavior; refresh before description and immediately before
publication). Frozen histories fail the test if materialized in Python.
Contract mypy passed 120 source files. Re-emitted the CompactAdmission
Jacquard phase, verified generated relation conformance and ran TLC:
CompactAdmissionPhase, CompactAdmissionSafety, CompactCountOwnership
and CompactEvidenceSafety all passed. That is bounded formal evidence
for the existing topology, not a proof of the native catalogue payload
guards.

Remaining: native compact still exposes physical count and compact
carrier observer operations to the application, and retains facade
preparation/settlement plumbing. This is not the complete LLM service
cutover and was not activated live.

## Compact successor context is retained, not recompiled

Each catalogue-admitted measurement retains its exact scope, boundary
selection and replay guard with the existing immutable measurement facts.
The compact attempt captures the bound budget limits and selects the
pending measurement's context when pending input is admitted; otherwise
it retains the source context. The successor opening now needs only the
attempt identity, native mount plan, timeout and poll mode. The owner
builds and checks the successor using that context, including exact replay
route/payload validation and the already admitted token limits. It
rejects caller-supplied replacement budget/guard facts on catalogue
attempts. Detached legacy fixtures keep the previous explicit context.

The strict facade no longer calls its Python successor-context compiler
or falls back to reassembling the successor request after a provider
compact result. A changed catalogue before the successor count refuses
the stale operation without submitting a count or repeating a compact.
The physical count/compact observation and final replay installation
remain at their existing boundaries. Host ABI 108; no shape ABI change
or new lifecycle topology.

Verification: actual exception-disabled model host and resident binding
built; contract mypy passed 120 files. The ten strict catalogue compact
fixtures passed, fencing the former Python context compiler and checking
same provider request/replay bytes against the independent portable
runtime, including native frozen history and a pending request with a
distinct scope and output budget. Refresh before description, before
successor count and before final binding all produce explicit refusals.
The adjacent catalogue, response route, initial budget and output recovery
suites passed 121 tests; the exception-disabled budget-book CTest passed.
This is a domain-ownership change, not a throughput optimization. Full
logical-generation/compact service acceptance remains outstanding.

## Compact physical join and final result receipt

The FF host associates each compact count or submission carrier with its
exact attempt and stream number. The existing generated CompactAdmission
relation still consumes the semantic result, but that receipt alone
cannot advance another effect, complete replay, or retire the attempt.
Only the existing HostStream generated join/refusal transition clears
the carrier guard. Early retirement while a carrier is live is an
explicit refusal, not an implicit cleanup success.

The catalogue profile finalizes through one typed native receipt with
the exact output pin, bound replay marker, successor token count, route
identity and provider usage, obtained from the retained compact attempt.
The facade no longer composes replay and usage from independently
observed proposal/count values. The legacy non-catalogue marker
completion is kept for its independent compatibility fixtures. Cleanup
errors are attached to the primary failure rather than concealing it.
Host ABI 109; the independently loaded shape image ABI and generated
compact topology are unchanged.

Added the `CompactPhysicalJoinSafety` product model over the generated
CompactAdmission relation. TLC passed the bounded physical ownership,
retirement and publication properties; removing the no-live-carrier
control guard violates NoUnjoinedPublication. The positive and mutant
checks are integrated in the existing model registry verification.
The model is a bounded abstraction of the payload ownership guard, not
a proof of arbitrary C++ effects.

Private verification: the final exception-disabled native host and
resident binding built. 144 pytest passed across catalogue service,
native response route, strict model and model-compaction strategies.
The catalogue fixtures compare full result/replay/usage with the
portable oracle and exercise premature retirement on source/submission
carriers and premature completion/retirement on successor count before
actual close. Mypy passed 120 source files, native budget-book CTest
passed, and generated CompactAdmission relation conformance was checked.
Full service migration remains outstanding: the facade still drives
the physical count/submission operation scheduling and observer adapters.

## Catalogue Compact is one FF-owner program

The strict catalogue path enters a single native compact program after the
source is admitted. Its unique owner retains source/pending measured
openings and drives the existing CompactAdmission generated phase:
source count, pending input admission and optional count, paired shape
descriptions, compact submission, owned successor count and final result.
The driver derives its next effect from the generated phase, not a second
phase machine. The only additional guard is an outstanding FF callback
credit, and physical carrier ownership is checked by the existing compact
and HostStream join relation.

Python receives only four typed effects: a count carrier, a request for
the caller's pending prepared input, a submission-observer credit, or a
finished result. The submission observer opens through the same program
and retains its existing attempt accounting and cancellation scope. It
cannot choose a different phase. The prior individual owner operations
refuse attempts already belonging to the program; missing program
capability refuses the catalogue profile rather than using a parallel
Python compact implementation. The portable and older standalone
non-catalogue paths remain separate. Host ABI 110, unchanged shape ABI.

Verification in the private native build: 210 focused/adjacent tests
passed (catalogue, response route, model-compaction strategies, strict
model, initial budget and recovery), exception-disabled budget CTest and
contract mypy (120 files) passed. The final sixteen strict catalogue
compact cases fence all prior auxiliary preparation, description,
successor and completion entry points, compare provider request and
full replay/result/usage with the independent portable runtime, and
exercise explicit pending count, all three count admission refusals,
frozen input, catalogue changes, cancellation on count and submission,
premature advance/retirement, competing finalization and retired program
identity. The actual FF program and CPython Portal binding were built
with the exception-disabled model configuration.

Re-emitted the CompactAdmission Jacquard relation and checked conformance.
TLC passed CompactAdmissionPhase, CompactAdmissionSafety,
CompactCountOwnership, CompactEvidenceSafety and the extended
CompactPhysicalJoinSafety product. The latter now checks duplicate
submission after an abandoned carrier; removing either the physical join
guard or the abandoned-carrier guard produces the intended invariant
counterexample. These are bounded topology and ownership abstractions.

Remaining for the full LLM Service goal: logical generation owner and its
observer settlement, plus whole-module acceptance. No live activation
or performance claim.

## Catalogue Generation terminal admission

The actual native stream now mints an ephemeral terminal owner for every
catalogue generation completion, not just LENGTH. The Portal converter
transfers the pin once. The existing HostStream physical join marks the
owner; settlement on its FF lane requires the exact owner and root
response, not reconstructed Python response fields. Only the native
terminal decision can enter the recovery program; non-LENGTH terminals
return a typed acceptance decision. Sync and async observers deliver the
same terminal handoff, release the pin, and present the immutable result.
Host ABI 111; shape ABI unchanged.

The private exception-disabled build and focused recovery, configuration,
strict-generation and initial-budget regression passed (130 pytest).
The new catalogue fixtures cover four shapes, sync/async observation,
reported/omitted usage, attempted pre-join settlement and one-shot receipt
consumption. Contract mypy passed (120 source files). Generated
ModelHostStreamPhase conformance passed. TLC passed the bounded
ModelGenerationTerminalJoinSafety product; removing the physical-join,
exact-root, exact-owner or single-consumption guard yields the respective
counterexample. This checks the abstract admission properties, not all
native implementation effects.

Remaining: logical settlement after optional recovery, exact usage boundary
and success accounting, and module-level acceptance. No live activation.

## Usage boundary follows the native logical generation terminal

The strict catalogue measurement retains its exact usage prefix inside the
native recovery/terminal binding instead of returning a prefix capsule to
Python. The immutable prefix remains the original one as recovery appends
new measurement facts. Normal completion publishes inside joined terminal
settlement; LENGTH publishes only on final native recovery settlement,
using the transaction's exact final response. Multi-response, missing
usage, anomalous and ineligible terminals do not publish. A changed
catalogue reports an advisory refusal without rewriting a successfully
joined provider response. The former independent catalogue publication
Portal operation was removed. Python observes the typed publication
receipt; the portable usage boundary implementation remains independent.
Host ABI 112; shape ABI unchanged.

The actual exception-disabled native host and resident image rebuilt.
131 focused/adjacent pytest passed, including four-shape sync/async
portable usage-delta parity, missing usage, attempted pre-join
settlement, refreshed catalogue before settlement, and scoped recovery
with single versus multiple physical responses. Contract mypy passed
(120 source files); rebuilt exception-disabled native budget-book CTest
passed. Both generated HostStream and RecoveryTransaction relations
conform. TLC passed CatalogueTerminalUsageSafety, a bounded product of
those relations; five guard-removal mutants demonstrate counterexamples
for unjoined, premature, stale, multiple-response and missing-usage
publication.

Remaining: native logical success accounting and residual generation
facade decisions, and whole-module acceptance. No live activation.

## Logical success accounting is native terminal settlement

The ordinary strict catalogue Generation now accounts its logical
success on the native lane, before delivering the terminal. It uses the
immutable response's usage, exact endpoint/model binding and the
physically accounted response identities, not Python's usage fields or
its asserted attempt list. The ledger validates the complete successful
physical receipt set and consumes those credits once, atomically with the
logical-success update. Physical totals are not added a second time.
A missing, failed, unrelated, mismatched or reused physical receipt
refuses logical success; an already submitted request is never reported
as an unsubmitted accounting failure.

The recovery program tracks the exact latest physically completed
response rather than allowing any previously recognized response to
satisfy its joined receipt. Its final logical accounting uses the
transaction's native response and exact physical identities, including
discarded responses when escalation occurred. The separate recovery-only
interface retains its caller's logical accounting contract; the ordinary
catalogue facade does not invoke it. Catalogue runtime construction binds
the usage adapter to the same native host. Stubs and the independent
portable runtime keep their existing explicit behavior. Host ABI 113.

The private exception-disabled host and binding rebuilt; 164 focused
and adjacent pytest passed, including four-shape synchronous and
asynchronous accounting parity, mismatched observer usage/attempt facts,
missing physical receipt refusal without resubmission, recovery parity
and a stale-root substitution at the recovery join. The expanded native
usage-ledger driver passed, checking duplicate, missing, failed,
keepalive, incorrect-model and reused receipt refusal. Standalone
Valgrind Memcheck on that driver found zero errors, zero bytes in use
at exit (258 allocations and 258 frees). Contract mypy passed 120
source files. RecoveryTransaction relation conformance and
ModelRecoveryBindingSafety TLC passed. The new bounded
ModelLogicalUsageReceiptSafety model passed, and its four deliberate
guard-removal mutants violate the respective exact-owner, exact-receipt,
physical-accounting or one-success properties.

The logical terminal/usage path is now native owned. Residual generation
facade failure/refresh policy and physical observer plumbing remain; the
module-level independent private-resident gate is not yet met. No live
activation or whole-process leak-freedom claim.

## One ordinary catalogue Generation call owner

Ordinary strict catalogue generation now enters one FF-lane call owner
before preparation. It selects the exact catalogue endpoint, retains
the catalogue generation and logical call identity, and admits just one
retained native generation opening. The retained measurement transfers
that identity into its immutable recovery and terminal authority. A
terminal from another logical call cannot settle this one, even when
endpoint and catalogue generation match.

The generated GenerationCall phase permits one explicit pre-invocation
stale-refresh credit only. Refresh requires a typed stale decision, no
accepted or semantic evidence and an unclaimed generation. Resume
requires a newer catalogue generation and the same endpoint, including
the original vision requirement. Provider retry remains exclusively in
the existing native logical retry relation. A refusal after a native
generation opening cannot request a second opening.

Generation failure is classified and logically accounted on the model
lane. A local pre-opening refusal or a failure after a joined response
does not manufacture an additional physical provider attempt. Normal and
recovered success consume the call when the native logical accounting
commits. The strict synchronous and asynchronous facades now drive
the same observer program, instead of the previous Python endpoint and
retry loops; the portable loops remain the independent legacy oracle.
The separate recovery-only interface retains its existing caller
contract. Host ABI 114, shape ABI unchanged.

Verification: the actual exception-disabled host and CPython binding
rebuilt. 220 focused/adjacent pytest passed: catalogue configuration,
generation/compact, output recovery, strict model, initial budgets,
usage, retry, switch and history admission. New cases cover four-shape
sync/async success parity, native failure accounting, one refresh with
no extra physical request, second refresh refusal, stale after a joined
operation, and cross-call terminal substitution. Contract mypy passed
120 source files. The new generated ModelGenerationCallPhase conforms
to its Jacquard definition, and TLC passed both phase and bounded
ModelGenerationCallSafety checks; six guard-removal mutants found the
expected authorization, observation, join and exact-identity violations.

Remaining: physical carrier observation/retirement and any residual
catalogue facade admission/configuration checks must be audited against
the service contract. The lower host retains physical stream join
authority; the facade still drives typed physical effects. Full
module-level independent private-resident and memory acceptance is
not yet certified. No live activation or performance claim.

## Generation physical credit and compatibility-route exit

The native Generation call now retains an opening credit until the FF
generation opening settles, then the exact host stream identity until its
physical join. The host-stream entry carries the logical call identity;
the actual close receipt releases the root credit, not a Python claim.
A joined root can transfer a second credit to its recovery program,
which remains held across count/submit/transform effects until native
completion or explicit abort. Failure settlement and retirement refuse
while either credit is outstanding, including before the opening is
published. The existing generated GenerationCall topology remains the
lifecycle authority. The new bounded carrier product model checks the
payload guards. Host ABI 115, unchanged shape ABI.

Strict catalogue generation, count, compact and switch advice no longer
call the Python compatibility route classifier. The selected native
binding policy still supplies the required observer facts, and actual
shape/policy/history/budget admission remains native. Mixed and portable
routes preserve their own explicit classifier. The explicit opaque
`catalog_extension` envelope is retained in the endpoint catalogue but
excluded from request capabilities; arbitrary unknown top-level provider
capabilities continue to fail strict image admission.

### Module-level validation (private source overlay, no live activation)

- Exception-disabled native host and resident binding rebuilt. Initial
  focused carrier cases 38 passed; the first large LLM suite found three
  bound-policy tests that exposed the catalogue extension issue
  (960 passed). Corrected at the endpoint boundary; 355 targeted binding,
  catalogue and preparation cases passed, then the expanded final
  LLM suite passed **1,257 tests**, including four-shape SDK/independent
  protocol and frozen legacy wire comparisons, cache, admission,
  settings, retry, recovery and compact. Mypy passed all 120 contract
  files. Native budget-book, usage-ledger and host-delay CTests passed.
- Ran the complete native model registry formal checker, not just
  inventory: all 335 reports passed (81 positive safety checks and 254
  expected mutant counterexamples), including generated-relation
  conformance and the new carrier product and its four mutants.
- Private resident operator dogfood passed both portable and native
  variants: real runtime startup, socket/CLI turns, SSE, all four
  shapes, think changes, cross-model compact, checkpoint and shutdown.
  The isolated preflight failure/next-turn test and harmless fixture
  tool round passed as well. The independent legacy process harness
  also passed both CLI/think/restart and cross-shape/restart matrices
  against frozen clean legacy commit `278746586f47da59a16db6e36b60e8378a3792bf`.
  The candidate was the private build overlay, not a release-clean
  checkout; the process harness was invoked explicitly rather than
  certifying the clean-checkout pytest fixture.
- Standalone model host Valgrind checks (success, cancellation and
  accepted provider failure) all passed with zero definite, indirect
  or possible loss and zero errors. The actual private resident
  operator test also passed under unsuppressed Memcheck, but Valgrind
  returned 99: 304 definite bytes in four blocks, zero indirect,
  1,216 possible bytes; allocation stacks show pydantic_core (240
  definite, independently reproduced exactly by import-only baseline),
  glibc `resize_scopes` (64 definite, loader stack; not independently
  reproduced in this run), and pydantic_core/rpds possible-loss stacks.
  No invalid read/write/free was reported in that run. Do not certify
  whole-process leak freedom or assume every loader loss is proven
  benign. The real private fixture tool round also passed under
  unsuppressed Memcheck (105.21 seconds); exit 99 with 2,664 definite
  bytes in 23 blocks, zero indirect, 1,264 possible bytes and no
  reported invalid read/write/free. The definite stacks comprise
  240 pydantic_core, 2,360 cryptography and 64 glibc resize_scopes
  bytes. An independent Python import/AESGCM initialization baseline
  reproduced the same 2,600 dependency bytes without running Pal.
  The remaining 64-byte loader allocation is reported explicitly.

### Pre-seal completion audit (superseded by the following section)

The caller-facing Python facade remains in use by the surrounding
resident until its integration contract is migrated. In particular, an
ordinary native logical call's retained generation input still needs an
owner-side seal of the *final* initial budget verdict (including the
exact physical count join); the facade observes the native advice but
the retained generation opening itself presently checks the call and
catalogue identities rather than consuming that budget seal. This is an
ownership correctness gate, not a microbenchmark. The broader resident
plan's no-Python-LLMRuntime-import gate remains unproved. Do not mark the
full LLM Service migration or release qualification complete yet.

## Initial budget authority joins the native generation call

The ordinary catalogue Generation owner now seals its own measured input
and the original immutable recovery facts. A local policy verdict is
terminal admission, while a provider-count plan leaves the call unready.
The retained count ticket carries the logical call identity; only that
call's original measured request can claim its single count opening.
A provider count observation alone does not grant generation authority.
The exact physical stream join publishes the native count verdict; an
unobserved count or a missing required verdict cannot authorize generation.
An immediate native conservative count settlement uses the same gate
without inventing a physical carrier. Retirement/failure settlement is
busy while the count opening/physical carrier is outstanding.

Generation admission consumes the ready gate together with the exact
immutable recovery facts and the existing route/catalogue checks. Compact
required and refused are not generation-authorizing terminals; a
permitted fresh catalogue generation resets the gate only after the
existing native refresh transition. Unbound preflight probes and the
compaction-source count API retain their separate contracts. No Python
wire change is required; the native capsules carry the count identity.
Host ABI 116; unchanged shape ABI.

The count gate is defined in `generation_budget_phase.inc` (Jacquard).
The accompanying bounded product model separates the opening, observed
verdict and physical join, and checks seed identity, admission, exact
join and retirement. Actual TLC passed both generated topology and
product with six expected guard-removal counterexamples. Runtime
payload/physical identity checks remain C++ obligations, covered by
direct retained-seed tests with a synthetic loopback provider, including
local compact required, count pending, observed-but-unjoined count,
count fit after join, over-budget count, and unobserved count close.
All four new cases passed. The focused module set passed 148 tests
without skips, mypy passed all 120 contract files, and the budget-book,
usage-ledger and host-delay CTests passed. The actual private operator
test passed both native and portable variants with the new gate.

The remaining acceptance work is the final expanded module suite and
independent legacy process comparison on the private candidate, followed
by the ownership/evidence audit. This is not a release or live activation;
the surrounding resident integration and its no-Python-import gate
remain separately scoped.


## Bounded LLM service acceptance — host ABI 116

The service domain owner's acceptance boundary is the typed model-host
Portal lane, not the whole resident's Python-import boundary.

| Requirement | Evidence |
| --- | --- |
| Native selection/settings and endpoint-generation lifecycle | Selection service, endpoint configuration, effort batch and model switch parity; durable transactional and stale-ID fault fixtures. |
| Native request/history/budget admission | Catalogue preparation and switch advice receipts, exact retained IR, initial count and budget seal tests, strict route tests. Provider I/O is not authorized by Python metadata. |
| Native logical generation and compact | FF owner programs, exact call/carrier and terminal admission, physical join, bounded retry, recovery and usage accounting fixtures. |
| Provider protocol compatibility | Four shape SDK/reference, independent public-recording and actual shape-image corpus tests; frozen independent Python wire oracle. |
| Existing caller contract | Private portable/native operator dogfood and separate legacy-process CLI/model/think/restart matrices; strict native provider path asserts it does not enter the portable SDK. |
| Engineering constraints | Exception-disabled model host and binding build, typed Portal values and immutable retained pins, same-owner FF lane and Lease-backed stream state; generated Jacquard model registry conformance and actual TLC. Existing caller-side presentation/cancellation plumbing and owner-local implementation callbacks are not claims of an all-repository reference-free build. |

Final evidence on business commit `c74712e7`:

- **2,408 tests passed with no reported skips** across the expanded local
  LLM module set (78 test files, including all four provider protocol
  shapes, SDK/reference recordings, cache, request admission, model
  selection, subscription fixtures, retry, compaction, output recovery
  and the independent frozen legacy wire oracle). The exact file list
  and pytest log are in the local build artifacts
  `generation-budget-module-files.txt` and `generation-budget-module.log`.
  Focused tests: 148 passed. Contract mypy: 120 source files. Native
  budget-book, usage-ledger and host-delay CTests: 3 passed.
- Full native model registry checker: **343/343** reports passed
  (83 safety checks, 260 expected mutant counterexamples), including
  generator conformance and the new exact budget/count-join guard model.
- Both private operator variants passed. Separate frozen legacy
  `278746586f47da59a16db6e36b60e8378a3792bf` vs native candidate process
  tests passed CLI/think/restart and four-shape model-switch/restart,
  including opaque Unicode user text and retained history. These were
  run with synthetic loopback providers, isolated runtime homes and no
  real provider credentials. The native candidate was the private build
  overlay, not a clean release checkout. A byte comparison of 370
  tracked LLM/model/host/include/binding/build files found only
  documentation differences and unrelated private execution-file
  isolation differences; LLM business sources and model binding
  contracts matched the tested candidate.
- Standalone native host Valgrind: three success/cancel/accepted-failure
  cases passed with zero definite/indirect/possible loss and zero
  reported errors. The four new direct budget cases passed under
  Memcheck, with no reported invalid memory access, 240 definite bytes
  in pydantic_core and 1,216 possible bytes in pydantic_core/rpds
  (zero indirect; unsuppressed Valgrind exit 99). The independently
  reproduced import-only baseline above explains the 240 definite
  dependency bytes. The real private native operator test also passed
  under final unsuppressed Memcheck (100.40 seconds, exit 99):
  304 definite bytes (240 pydantic_core and 64 glibc resize_scopes),
  zero indirect and 1,216 possible dependency bytes, with no reported
  invalid read/write/free or uninitialised-value error. The 64-byte
  loader allocation remains separately reported, not proven harmless.
  The earlier real private fixture tool-round Memcheck remains recorded
  above. No whole-process zero-leak claim is made.

This closes the bounded domain-owner milestone: the strict catalogue
facade delegates admission and provider lifecycle authority through the
native model host, rather than reconstructing its own provider route
or trusting its own budget verdict. The portable implementation remains
an explicit legacy oracle. The surrounding application still imports
the Python LLMRuntime facade for endpoint snapshots, caller-side
presentation/effect adaptation and integration; deleting that import
belongs to the broader resident owner handoff, not this module's
acceptance. No production package, live service, main branch or remote
repository was changed. No speedup estimate is claimed without a
separate benchmark and release build.

## Original plan Stage 2 remains open — terminal model selection (host ABI 117)

The previous bounded acceptance is not the full
[native resident cutover plan](native_resident_cutover_plan.md#2-原生-llm-service同时收归-modelthink-的领域事务)
gate: the Native composition still instantiates the Python `LLMRuntime`
and the logical Generation/Compact facade still drives typed effects.
Keep the original no-Python-LLMRuntime and no caller RPC composition
completion gates unchanged.

The strict catalogue model selection now invokes a single typed
`commit_selection(HostSelectionCommit)` operation. The existing model
FF lane owns effect order and completes the existing Jacquard selection
transaction inside the same pending owner. Before effects it checks
the exact catalogue revision, declared/allowed effort level and the
observed configured endpoint; before durable CAS it rechecks the
native catalogue and stored active setting. The terminal reply contains
partial-effect receipts, including on storage failure, and never
leaves a selection ticket outstanding. The original two-step contract
remains for explicit standalone transaction tests; the strict
catalogue facade no longer invokes it. Missing terminal command is
refused on strict catalogue composition.

The Python compatibility observer consumes the native terminal, rather
than authorizing its storage transaction. A synthetic change to a
detached facade generation is no longer a post-effect commit guard;
a stale revision is refused through the authoritative native
catalogue at admission. If the detached observer fails after a
successful native commit, the surfaced failure accurately says
`settings committed=True`; it cannot undo or misreport that commit.
Native failure receipts are still applied and partial effects remain
visible. These are intentional changes to the former synthetic
observer-fault contract, not changes to healthy model selection.

Focused verification on the private isolated build: 113 tests passed,
including native settings, selection, switch and endpoint configuration
fixtures; direct single-call tests cover stale generation/observed
configuration, invalid effort before effects, forced SQLite rollback,
no outstanding terminal ticket and subsequent successful selection.
Existing Jacquard `ModelSelectionCommitPhase` relation conformed to
its pinned DSL; actual TLC passed the phase and the existing
`ModelSelectionCommitSafety` model. Contract mypy passed 120 files. Both private native/portable
operator model-and-think switch variants passed (2 tests).
No live activation, performance claim or full resident acceptance.

## Catalogue-bound native effort write (host ABI 118)

In the strict settings/catalogue composition, `/think` no longer
performs a Python-side model effort lookup followed by an independent
durable settings write. The value-only `HostCatalogueEffortCommit`
command carries the admitted catalogue generation, optional endpoint,
normalized requested level and timestamp. One model-lane operation
selects the active/explicit endpoint, checks the exact catalogue and
its bound strategy's declared/allowed levels, rejects a stale or
in-flight configuration/selection transaction, and writes and
publishes the effort setting with the existing native settings owner.
An inactive model's setting does not replace the active model's view.
The typed reply includes endpoint/choice facts on invalid input and
the storage extent separately on a database refusal. This is a single
synchronous owner operation dispatched through FF/Portal; it adds no
new lifecycle state machine.

The facade only normalizes the public text and renders the terminal
receipt. The old unconstrained setting command is retained for explicit
low-level settings tests, not the strict catalogue `/think` route.
Strict catalogue composition rejects a host lacking the new contract.

Focused native/portable selection, effort, model switch and endpoint
configuration regressions: 120 passed, no skips; contract mypy: 120
files passed. The new direct and facade fixtures check stale and
missing endpoints, invalid levels, a pending selection, plugin batch
refusal, active and inactive setting publication and injected SQLite
rollback. They also fence the former Python level/policy lookup and
split write. No provider request is performed by this setting operation.
The actual exception-disabled model host and Portal binding rebuilt
on the private isolated source overlay. Both private operator variants
passed (2 tests), and the independently frozen legacy CLI/think/restart
comparison passed against the private candidate.

This closes another settings operation, not the original Stage 2
completion gate; the `LLMRuntime` composition and remaining
high-level request lifecycle handoff are still open.

## Catalogue-owned output limit and budget query (host ABI 119)

The strict model service now exposes one value-only
`HostCatalogueOutputQuery` over the existing model lane. It resolves
the selected/explicit endpoint for the requested catalogue generation,
reads its bound output ceiling (or the configured context-window
fallback), and returns both the raw optional endpoint limit and the
effective output budget. It preserves the distinction between an
unknown endpoint limit, a caller-specified positive budget and the
runtime fallback. The native policy compiler and this query share
the same global output ceiling. No provider request, history scan,
budget count, settings mutation or Python route selection is
performed by this query.

Strict `resolve_max_output_tokens` and `resolve_output_budget`
consume that typed receipt. The facade normalizes numeric/text wire
inputs only; a missing command refuses strict composition, a stale
catalogue refuses the query, and missing endpoint rules are not a
portable fallback. The portable implementation remains the independent
local behavioral reference. This is a single read-only owner operation,
not a new lifecycle state machine.

The targeted differential fixture passes: explicit max, context
fallback, unknown limits, missing endpoint, explicit whitespace,
request bounds (including arbitrary precision positive integer
inputs), and stale/invalid requests. It fences the old Python route
selection and split limit lookup and requires no provider I/O.
The actual exception-disabled model host and binding rebuilt on
the private isolated overlay; contract mypy passed 120 files. The
focused selection/model/strict-catalogue and fallback regressions
passed 159 tests, no skips; both private operator variants passed.
The original Stage 2 gate remains open.

## Catalogue-owned selection settings capture (host ABI 120)

The strict catalogue's refresh and selection snapshot now pass a
`HostCatalogueSettingsQuery` (generation, inventory mode, timestamp),
not a Python-reconstructed list of effort declarations. Native retains
the configuration's accepted endpoint order alongside its lookup map
and publishes both in the same catalogue commit. The model lane builds
the selection capture from its already bound generation rules, retains
the existing admitted endpoint vs externally observed setting policy,
and preserves active-first default repair and atomic effective snapshot
publication. Stale catalogue or a concurrent selection/configuration
transaction refuses capture. The returned diagnostics include the exact
allowed levels for the rejected declaration; they do not trigger a
Python policy lookup.

The original raw selection capture and effort batch interfaces remain
explicit standalone settings APIs. Strict runtime refresh and selection
snapshot no longer call the raw capture or `_effort_declaration`.
A strict composition without the new command refuses admission. The
operation adds no state machine or provider effect.

Verification includes nonalphabetic catalogue ordering and replacement,
stale generation, pending selection, plugin batch refusal, rejected
declarations, active-first repair after a later invalid SQLite field,
and independent portable selection snapshots and durable settings
comparisons. The actual exception-disabled host and binding rebuilt;
mypy passed 120 files. An old instrumentation test expected one of the
former raw RPCs; it now asserts exactly one native catalogue command
and explicitly fences the raw RPC while retaining all semantic and
failure assertions. The final focused suite passed 151 tests, no
skips; both private native/portable operator variants passed.
No full resident completion or live activation
is claimed.

## Read-only catalogue model switch assessment (host ABI 121)

Pinned-history control advice in the strict catalogue path now calls
one `HostCatalogueSwitchQuery`, rather than first preparing a
generation-shaped budget through the runtime facade and then passing
that budget decision back to the switch assessor. The model lane
checks the exact target policy, resolves the source model from its
admitted catalogue, compiles the target's effective policy without
persisting a setting, measures the retained history and evaluates the
fixed view under the existing native replay guards. The native local
budget verdict is the capacity authority. The checked history
projection and fixed view remain detached; there is no generation seed,
count ticket, compact attempt or provider submission.

The command refuses a persistent policy, provider count verification,
a pre-admitted wire/budget guard, override ceiling, mismatched target
or nonempty caller history scope. It uses the existing read-only
budget/switch contracts and the synchronous constexpr FF budget policy;
no new lifecycle state machine is introduced. The Python facade
contributes semantic history pins, fixed prompt, cache snapshot
identity and explicit policy facts, and renders the returned advice.
Portable/mixed and explicit materialized request advice remain
separate contracts.

The model-switch suite passed 45 tests. The new fixture fences
the former Python compile and two native RPCs in the strict pinned
path, compares the complete three-field advice against the prior
two-call catalogue contract for empty/continuity/opaque/cross-binding
histories and verifies no settings mutation or L materialization.
Existing portable comparisons and normal generation history refusal
assertions remain independent checks. The actual exception-disabled
host and binding rebuilt; contract mypy passed 120 files. The broader
focused suite passed 153 tests, no skips; both private operator variants
and the frozen independent legacy four-shape switch/restart comparison
passed. The targeted suite was rerun after adding strict fixed-prompt
overflow and stale-generation refusal assertions (45 passed).
Original Stage 2 completion remains open; this is not a release
or live activation.

## Native advice for explicit materialized history (host ABI 122)

The same read-only catalogue switch query now accepts a fully
materialized semantic request as an explicit input variant. It
decodes that request once, derives the handoff/unbound-opaque facts
and fixed view from native message regions, and reuses immutable
request pins for the native route and fixed-budget checks. No
Python replay compatibility or effort-marker scan participates in
the strict catalogue path. The ordinary pinned control query is
unchanged and continues to avoid materializing settled L. A
projected request without the proper captured control-history view
is explicitly refused rather than silently materialized or sent.

The targeted fixture compares all three advice fields against the
pinned query and former two-call contract, fences the old Python
compile/replay/effort checks, and tests true unbound reasoning,
ordinary and opaque replay, and read-only state preservation.
Portable Python comparison matches the normal cases. The existing
strict-native behavior is intentionally retained for same-model
ordinary replay across different access identities: it requires
Compact, although legacy advice misses the conflict; both numeric
budget fields still match. The test records this difference
explicitly instead of weakening the real replay admission.

Actual exception-disabled host and Portal rebuild and contract
mypy passed; the targeted model switch suite passed 45 tests,
the broader focused suite passed 153, and both private operator
variants passed. No new state machine, provider submission or runtime activation is
introduced by this query. Stage 2 remains open.

## Catalogue-owned effort panel and explicit inventory (host ABI 123)

A single typed `HostCatalogueEffortRead` query now supplies either
the admitted endpoint's (or explicitly selected endpoint's) effort
panel or the ordered catalogue inventory. It resolves the model's
bound declared/allowed/default policy and observes its configured
effort on the model lane. The panel operation does not repair or
publish a setting. The inventory operation preserves the former
ordered, per-setting default repairs and stops on the first refusal,
without replacing the active selection view. The typed storage
extent, invalid-declaration diagnostics and catalogue generation
remain explicit. Concurrent selection/configuration refuses the
query. No provider or generation effect is involved.

Strict `thinking_status` and `thinking_levels_snapshot` now consume
these receipts, rather than reconstructing the binding policy and
submitting an independent settings batch. A plugin's explicit
staged settings transaction remains a separate owner: the direct
catalogue query refuses to bypass it and the existing staged
adapter preserves its read/write semantics. That explicit staging
boundary is not a provider or language-selection fallback.

Targeted verification covers the portable panel comparison,
no status repair, inventory repair/order, stale revision, staged
readback, and preservation of earlier committed repairs on a later
invalid SQLite value. The instrumentation test asserts exactly one
catalogue inventory query and one selection capture query in
their respective operations and fences the former raw RPCs.
13 targeted tests passed, broader focused suite 152 passed, and
both private operator variants passed. Contract mypy passed 120 files
and the actual exception-disabled host/binding rebuilt. No new lifecycle
state machine or live activation. Stage 2 remains open.
