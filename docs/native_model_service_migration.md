# Native model service cutover

**Completion contract, not a declaration of completion.** Python behavior
oracle: main `278746586f47da59a16db6e36b60e8378a3792bf`. Native starting
point: `86796315`. Do not edit the user's main worktree or activate a
partially migrated service. New business interfaces use values or ownership
transfer; non-owning access is through Lease, not unconstrained references
or forwarding references.

The resident holds an erased Model Service, not a provider/shape dispatch
table. The stable native ABI supplies mechanism interfaces. Independent
shape, common-strategy and model images compose at runtime; model images
bind URL, exact model, auth, shape, strategies and hooks. A model may reuse
shapes and policies without rebuilding them or the resident. Keep the
existing endpoint IDs and database uniqueness. FF drives async operations,
Portal supplies typed erased calls/RPC, Lease protects owner-local values,
and Jacquard generates every state machine with actual TLC verification.
No Python production inference compiler/codec/strategy/SDK/worker or
automatic engine fallback is allowed at the final cutover.

## Acceptance inventory

- [x] Channel reply authority remains in the envelope; channel-only data
  never enters new model IR. Historical satellite fields remain in durable
  records but are excluded from provider projections. Scope expiration
  proofs remain separate from shape admission.
- [x] Independent runtime-loaded shape, common-strategy and model factories;
  generation pins cover the full logical turn, native typed errors and
  retirement/drain. No runtime model/shape decisions in the resident.
- [x] Native preflight and generation from the owner-pinned L/R and frozen
  tool surface, including budget, exact count, original/effective replay
  guards, acceptance, cancellation, same-endpoint retry and length recovery.
- [x] Native cache policies: implicit/disabled, hybrid, explicit S/T + tail
  (52 on verified routes), Anthropic economic anchor/frontier. Verify actual
  marker sites, wire bytes, usage presence and admission/acceptance receipts.
  Retain local projections independently of provider TTL. Preserve scope
  isolation, reminder estimates, bounded paid keepalive and hot-only
  compact claims. No fabricated cache hit.
- [x] Native standalone compact and semantic checkpoint, source selection,
  schema validation and successor count; memory alone commits L replacement.
  Incompatible route/model replay requires explicit source handoff.
- [x] Native model-specific request controls, DeepSeek response hook,
  Gemini interaction continuation, Responses WebSocket continuation,
  OAuth refresh/usage pause, provider evidence and error fidelity.
- [x] Resident, BTW and all production model callers including Bunshin use
  the same native service. Retain sidecar process and RPC authorization
  boundary; transfer semantic IR, not provider wire. Keep Python business
  plugins/control UI and test oracle out of inference execution.
- [x] Remove Python production compatibility and independent provider-call
  entrypoints. All 22 existing enabled endpoints must pass native admission,
  loopback provider and end-to-end path tests. Do not infer success solely
  from a shape image existing.
- [x] Compare observable parity with Python for every operation, including
  exact compatible prefix/cache effects, accepted replay, typed failures,
  missing usage, reset and reload. Full local pytest batches, CTest,
  contract checks and actual TLC with relevant negative mutants; no-exception
  build, Valgrind and performance measurements. No GitHub pushes.
- [x] Derive human-format release from exact development commit. Externally
  activate only the verified coherent generation while idle, protect
  configuration and L1; subsequent compatible peripheral hot reloads do
  not require host restart. No unauthorized paid provider probes.

No item is complete until its production-path proof and matching parity
test are recorded. A test-only fixture or an optional ABI declaration is
not production-path evidence.

Satellite boundary verification: exception-disabled build, 43 CTest, 275
focused projection/control tests, 232 compatibility/contract tests, 248
additional runtime/cache/compact tests, and private live-config/history
replay selected direct Native without any external provider submission.

Model assembly milestone: production native mounts now require an explicit
model assembly image, independently loaded from the shape image. A value-
owned erased ShapeFactory capability is passed to the ModelAssembler;
a single existing registry generation owns both image lifetimes and the
returned service. Failed model binding cannot retry direct shape creation
or retire the published binding. This is the first assembly seam, not yet
the independent common-strategy binding or the final native-only ingress.
Verified: CTest 43/43, 294 Python/native parity cases (1 opposite-mode image
test skipped), and the new wrong-module/missing-module regression. Actual
registry/host/compact/etc. TLC suite: 40 safe checks, 133 expected mutant
counterexamples. The resident is not yet activated.

Common strategy milestone (ABI 48): the model assembler now receives an
immutable owner-lane Lease to the independently mounted strategy module.
The registry pins shape, assembly and strategy images together. Responses
and Chat Completion use the erased selection operation for S/T, explicit
chase-tail and hybrid, including native compact; selection is no longer
duplicated in the codecs. Codecs still collect the incremental candidate
coordinates and own wire rendering and evidence. Both ABI exception and
Lease-checking modes are validated. The remaining policy/model hooks are
still migration work.

Verified exception-disabled build, CTest 43/43, 292 focused native/Python
parity cases (9 skips), independent real loopback strategy-image replacement
with an older open stream (4 versus 1 wire breakpoints), 22 architecture
contract checks, and the isolated three-image registry lifecycle under
Valgrind (0 errors, 0 bytes in use at exit). Actual TLC rerun completed: 40 safe model checks and 133 expected
mutant counterexamples (exit 0). This does not claim full end-to-end
Valgrind or complete production activation.

Catalog/policy boundary: retained wizard discovery metadata is separate
from provider request capabilities; endpoint-declared capacity, tools,
vision and thinking fields remain authoritative. Old persisted snapshots
are preserved, and unknown wire extensions still refuse direct admission.
Verified both GLM-style chat and Messages bindings with catalog overrides,
native admission, exact portable/native loopback request bodies and explicit
unknown-extension refusal. 195 endpoint/shape/cache/hook regressions pass.

DeepSeek response module milestone (ABI 49): `pal_model_deepseek_assembly.so`
owns the response grammar and stream-local adaptation. A generic typed
hook factory is bound through a read Lease; the shape's existing FF/Portal
stream lane consumes owned observations. Native raw tool-input adaptation
precedes semantic validation, and only the separately bound model image
can recognize textual DSML. Ordinary Messages images remain strict.
Markdown/quoted/code examples and reasoning never become body protocol.
Malformed reserved envelopes return a submitted protocol failure.
Synthetic call receipts drain in order before a successful physical join.
Truncated hidden envelopes retain provider replay for length recovery.

The built-in endpoint manifest selects the image without substituting
arbitrary provider/endpoint overrides. Ordinary multi-round generation now
admits the normalized DeepSeek semantic history and omits unsigned thinking
exactly as the Python Messages codec does. The adapted-inventory flag stays
durable but is local projection metadata. The recovery-chain replay proof
and native continuation orchestration remain explicit debt; retaining the
length replay alone does not prove native recovery.

Verification: exception-disabled build, CTest 43/43; 422 focused model,
cache, provider, history and shape regressions (1 opposite-mode ABI skip);
125 Python hook/endpoint/architecture regressions; mypy 102 files. New
native hook tests exercise actual loopback JSON and per-character SSE,
malformed protocol, native tool-input grammar, multiple call receipts,
reasoning and examples, preserved length replay, and two-round wire parity
with a frozen left. Production invoker regression forbids Python transport
and normalization calls and still completes. Both actual configured
DeepSeek endpoints selected direct and completed isolated loopback calls
with dummy credentials. No external provider submission or live activation.
Actual TLC: 41 safe and 135 expected mutant counterexamples, including
`ShapeHookBatchSafety` and deliberate lost-receipt/early-join mutants.


DeepSeek private recovery milestone (ABI 50): a cloneable model-owned
replay review folds the exact ordered private R fragments through a
Jacquard-generated grammar. The shape supplies raw typed parts and owned
accepted parts only for marked fragments. Same binding, active region,
the exact safe semantic projection and an intervening continuation are
required; neither a flag nor an alias grants replay authority. Normal
history allocates no review. The closing fragment now owns the accepted
Messages replay plus provider source, so a three-attempt chain can merge
without losing the earlier provider replay. Retained budget generation
input preserves the private metadata for model validation, not for L1.

Verified: both contiguous and retained-budget native paths match the
portable request wire and visible/tool semantics over three fragments,
in JSON and per-character SSE. A production invoker test explicitly
forbids Python transport and hook execution through all three attempts.
Six malformed/tampered/foreign/frozen/interrupted replay cases refuse
before HTTP. CTest 43/43; 366 focused Python/native cases, 1 opposite ABI
skip, plus 11 direct/retained recovery regressions and 65 final
native hook/retained-input regressions. Actual TLC: 43 safe
models, 137 expected mutant counterexamples, including generated recovery
phase and exact endpoint/semantic guard mutants. Mypy 102 files.

Remaining replay debt identified by the parity audit: the portable
invoker rebinds accepted native replay after the DeepSeek hook, even when
its normalized response has no replay. The native hook currently clears
ordinary adapted replay, and the merged recovery's subsequent ordinary
history proof is still strict raw/semantic equality. This needs an
explicit model-owned accepted-replay proof/repair (including raw source
versus effective payload), rather than assuming that direct generation
or the recovery merge alone establishes exact multi-turn replay parity.
The recovery-loop orchestration itself remains Python in this stage.


DeepSeek accepted-replay milestone (ABI 51): the model image now binds
accepted Messages replay itself, following portable inventory and raw
source semantics. Exact native certification is emitted only after this
binding. No Python accepted-replay repair is required. Ordinary
text/reasoning keeps the original replay, normalized native arguments and
synthetic calls retain raw source where changed. Subsequent projection
decodes original/effective shape payload separately and the model proves
both normalized semantic inventory and exact reconstructed effective
payload. Merged recovery sources are replayed through the same model fold
attempt by attempt, and a later frozen-L request is tested. Diagnostic
source alone cannot authorize a different tool call or a different wire.

Verified production invoker with Python transport, hook, and
accepted-replay binding deliberately disabled. Portable/native replay
payload and source payload parity (synthetic IDs normalized for fixture
comparison), including native args, Markdown examples, textual and
structured reasoning, mirrored native calls, 3-fragment recovery merge
and subsequent frozen history wire. Mutated source/effective payloads,
including a mutated source whose effective semantic inventory still
matches, reject before HTTP. CTest 43/43; 479 broad regressions (1 opposite
ABI skip), 73 final optimized hook/replay tests plus the production
invoker streaming variant, actual TLC 43 safe and 137 expected mutant
counterexamples. A read-only audit of all 22 configured enabled endpoints with synthetic
credentials and an ordinary isolated request now selects direct for 16;
remaining access blockers are the 3 Gemini continuation routes and 3
ChatGPT OAuth/WebSocket routes. This is admission evidence only, not
complete runtime or provider validation. Native recovery orchestration
and other acceptance inventory items remain outstanding.

Gemini model continuation milestone (ABI 52): a separate runtime model
image owns bounded per-binding parent selection and stale-parent
classification. Its read-Lease factory binds through the generic assembly
contract. The Gemini shape maintains incremental canonical input/root
digests and immutable wire-cut satellite coordinates. Parent reuse is
proven by actual response message identity, exact scope and root, exact
input extent/digest, eligible replay and a nonempty suffix. Frozen wire
can be sliced within a chunk without rematerializing L. Full fallback
pins are retained only when a parent is chosen.

The model can authorize one full same-endpoint retry after physical join
on explicitly classified 404 stale-parent evidence. A second rejection,
unrelated failure or parent mismatch remains a failure. Rejected stale
parents are retired, intentionally avoiding subsequent useless attempts
with an already-invalid reference. The generic shape stream has a
Jacquard-generated Retry edge, with independent guarded TLC verification;
no HTTP-layer provider dispatch or engine fallback is introduced.
Per-response HTTP head receipts record the actual submitted wire sizes and
parent/full modes. The parent book is not a history acceptance owner:
future reuse requires the actual replay in the submitted semantic history.

Verified exception-disabled build, CTest 43/43, 372 broader native/Python
and architecture regressions (1 opposite ABI skip), plus 3 one-shot and
retained-budget tests added after the broader run. Native production
invoker loopback tests in JSON and SSE explicitly forbid the Python
transport, codec and lineage operations and compare the chosen suffix
against portable ResponseLineage, full fallback, stale invalidation and
wire diagnostics. Both inline and frozen replay, root/scope/prefix/tools
changes, source replay, image change, and failed parent proof are tested.
Mypy 102 files. Actual TLC 44 safe and 141 expected mutant counterexamples,
including before-physical-join, unrelated error, prior-semantic-output and
retained-fallback mutants for ShapeParentRetrySafety. Read-only audit of
the three configured Gemini auto endpoints selected direct for ordinary
requests; each independently completed an initial and chained native SSE
loopback using its existing policy and synthetic credentials. Ordinary
configured API-key route admission is now 19/22 based on the prior audit
and these three additional endpoints, not a full runtime acceptance.
Semantic-compaction purpose and metadata-derived scope admission still
require a typed native generation context. ChatGPT OAuth/WebSocket,
native orchestration and the remaining acceptance inventory are not
complete. No external provider submission or live activation.

Gemini purpose/scope milestone (ABI 53): the closed Generate operation
now carries an owned typed purpose and fallback logical scope independently
of the provider wire. Both contiguous and retained measured inputs carry
the same context. The canonical scope wins over legacy metadata. A compact
request may chain to existing exact lineage but does not publish a new
parent record, matching portable behavior. The transitional facade converts
its original metadata at ingress; no Python transport, codec or lineage
execution is needed for these cases. In the native model output, scope,
purpose and lineage authority remain separate from L/R projection ownership.

Focused verification: 26 Gemini continuation tests, including retained
and inline special-purpose parity, production-path legacy/canonical scope
selection with Python codec and lineage forbidden, CTest 43/43, mypy
102 files. The read-only 22-endpoint audit confirms 19 ordinary direct
routes and only the three ChatGPT OAuth/WebSocket endpoints blocked on
access; all three configured Gemini endpoints also select direct for
the semantic-compaction and legacy-scope combinations.
Broader verification: 281 tests passed and one opposite-mode ABI skip;
the architecture inventory caught three unnecessary dynamic capability
lookups. They were replaced by the explicit typed attribute and existing
capability negotiation convention; the affected native and architecture
rerun passed 39 cases (9 deselected), and mypy passed again. No new state
machine or generated relation changed since the ABI 52 actual TLC run.

WebSocket transport capability milestone (ABI 54): composed model
generations now receive the real resident-owned erased WebSocket port in
addition to HTTP. A Lease owner cell on the model FF lane owns unique
libuv connection objects, with monotonically issued socket capabilities,
bounded admission, immutable transport proxy/CA policy and explicit
wrong-owner/closed/capacity refusal. Each capability can detach only its
own identity; host drain can unpublish and detach all connections even
on a quarantined generation. Lower libuv callbacks own their storage
until physical settlement. The FF awaitable releases the socket access
Lease immediately after submission and retains only the intrusive
receiver while suspended; creation failure is typed in the
exception-disabled configuration.

Verified CTest 44/44, actual loopback WebSocket transport, FF awaitable
open/send/receive and capacity, wrong-owner, pending cancellation,
idempotent detach, closed admission and libuv loop closure. Broader
native/WebSocket/model suite 80 passed (8 environment/ABI skips); full
WebSocket driver environment then passed 30/30, including the new owner
driver using the constexpr FF awaitable. Valgrind independently reports
zero errors and zero bytes retained on both pre-open cancellation and
actual loopback echo/cancellation. A new guarded TLA table model checks
identity freshness, pending ownership, shutdown and detached admission;
all four intended mutants produce the expected counterexample. It
does not introduce a new runtime phase machine. Responses socket codec,
connection selection/continuation, OAuth and production admission remain
outstanding.
Full model registry TLC (including the new owner invariants): 45 safe
checks, 145 expected mutant counterexamples. Separate generated
WebSocket phase, operation, handle and bridge conformance/safety suites:
12 safe checks and 24 expected mutant counterexamples. Both runs exited
zero with the approved TLC jar.

Subscription wire-policy milestone (ABI 55): an independent
`chatgpt_assembly` now binds a read-Lease model wire policy. The
Responses shape supplies owned incremental input items and a root value,
and uses an item read Lease for model guard validation. Subscription
system role mapping, unsupported parameters, forced store=false,
tool namespace wrapping and outbound replay namespace are implemented in
the model image, not in the resident or generic IO. The transformed wire
is what gets frozen. Namespaced provider tool items retain exact raw
replay; unknown namespaces are refused at item opening, closing and
terminal validation, while ordinary unbound Responses remain strict.
Nonstream admission refuses before submission; incomplete or bare
terminals cannot claim successful subscription settlement. The existing
Responses generated state machine owns the phase relation; no new
phase topology has been introduced.

This milestone uses only isolated HTTP/SSE shape fixtures with synthetic
credentials to compare the exact request and tool/replay parity against
the portable subscription codec (including frozen history). It does not
claim production WebSocket submission, profile refresh or quota pause
ownership. The actual configured ChatGPT endpoints remain excluded from
native admission until those mechanisms are joined.
Verification: exception-disabled build, CTest 44/44, 401 broad portable/
native/architecture regressions (1 opposite ABI skip), and 175 final
Responses/provider/marker tests after correcting the active empty-string
argument placeholder check. The 20 dedicated subscription cases include
full/frozen wire parity, exact namespaced replay, item-open/item-close/
terminal namespace validation both with and without streamed argument
deltas, no accepted tool on failed/incomplete/missing terminal, and
nonstream refusal before wire. Actual TLC on
`SubscriptionResponseSafety`, extending the generated Responses item
relation, passed; all four deliberate missing-namespace-guard and
incomplete-success mutants produced their intended counterexamples.
The new guard model is in the full registry proof runner.

Immutable WebSocket wire milestone (ABI 56): the generic transport now
accepts a transferred chunk manifest as a single logical message without
concatenating or reserializing frozen bytes. Libcurl owns frame masking,
fragmentation and partial writes; the owner lane advances bounded
fragment batches, releases only fully consumed pins, and validates
incremental text UTF-8 across chunk boundaries. Invalid manifests are
refused before wire and do not invalidate a usable connection. Real
loopback text split inside Unicode code points, large binary fragments,
invalid-manifest refusal and cancellation during a backpressured 32 MiB
manifest are verified. The existing generated WebSocket operation phase
is unchanged; the added `WebSocketChunkSendSafety` guard model proves
release only after actual consumption, exact prefix, no early success
and typed failure. Actual lower ownership TLC: 5 safe checks, 13 expected
mutant counterexamples, including the four new broken-fragment mutants.
Actual full model-registry TLC, including the subscription guard:
46 safe checks and 149 expected mutant counterexamples. The isolated
fragmented-text path under Valgrind retained 0 bytes and reported 0 errors.
Final exception-disabled build, CTest 44/44, 111 focused WebSocket/model/
subscription/Gemini regressions (1 opposite-mode ABI skip), and eight
repeat backpressure cancellation cases passed. The actual production
Responses WebSocket model operation, connection-specific previous-id
selection, and OAuth remain unported; the manifest is a transport
mechanism, not evidence of direct subscription route availability.

Native Responses socket generation milestone (ABI 57): the subscription
assembly now selects a typed generation transport, and the same Responses
shape builds the exact `response.create` chunk manifest from the existing
frozen projection, preserving model-owned wire adaptations. An independent
socket backend implements the common Portal method table; its constexpr FF
awaitable opens, sends and receives on the resident model owner. No
Python WebSocket worker, codec or stream parser is used for these isolated
native operations. The lower transport only sees generic socket actions.
The Jacquard `ModelSocketStreamPhase` relation models one lower credit,
physical action join, cancellation and terminal drain. No successful
history acceptance can precede complete semantic settlement. Actual
socket send receipts report bytes and parent mode without a fabricated
HTTP status; the transitional facade keeps these distinct from HTTP heads,
including filtered presentation polling.

Verification to date: 13 dedicated real loopback model socket tests,
contiguous/frozen exact portable request parity, fragmented inbound JSON,
text/tool replay, unknown namespace/incomplete failure, peer close,
401 upgrade with not-submitted extent, cancellation before first pull
and pending receive cancellation with presentation send receipt. Early
acceptance fails, successful joined acceptance closes, failed terminal
acceptance refuses. No external provider access. Initial phase closes each
socket at its terminal; the connection-affine reuse/parent strategy and
OAuth profile remain required before the three configured subscription
routes can be admitted. The new guarded state model is registered for
actual TLC including early-join/cancel-credit mutants.
Exception-disabled final build and CTest 44/44 passed; 146 focused
socket/model/architecture regressions with 1 opposite ABI skip, plus
the expanded 13 direct acceptance/poll cases and mypy 102 files.
Actual generated-relation conformance, socket stream topology and
guard model are safe; all four deliberate physical-join, cancellation
credit and premature-success mutants produce their intended counterexamples.

Connection-affine socket reuse milestone (ABI 58): the subscription
model supplies the 55-minute reuse policy through the erased wire
strategy. A model service generation owns at most one idle socket
carrier. The generated socket stream relation now includes probing and
negative-probe recovery before any provider submission. Active sockets
remain exclusive to their streams; timeout-key changes use monotonic
epochs, so an older active request may settle honestly but cannot
overwrite the current idle carrier. Failed/incomplete/cancelled streams
never return reusable sockets. A successful exact terminal transfers the
unique socket and its last provider ID into the idle slot; a later
generation reload owns a new slot. This matches the portable connection
ownership and one-idle economics, independent of parent selection.

20 direct socket cases passed, including sequential reuse, failed and
peer-closed socket replacement, timeout binding change, credential/image
replacement with synthetic credentials, and overlapping requests on
equal/different timeout epochs. Actual updated generated topology and
stream/reuse guarded TLC passed with all eight deliberate adverse
mutants. Prior ABI 57 full registry run finished with 48 safe checks and
153 expected mutant counterexamples. Exact previous-response prefix
proof, one-shot first-frame stale-parent retry, endpoint deactivation
retirement and OAuth remain outstanding.
Final exception-disabled build, CTest 44/44, 153 broader native socket,
host, model and architecture regressions passed (1 opposite ABI skip).

Exact connection-local continuation milestone (ABI 59): Responses and
Gemini use a common native incremental lineage mechanism and model-owned
bounded parent book. Subscription Responses reuses only the exact
accepted wire prefix on the same exclusive carrier; root, scope, raw
replay identity, input digest and last provider ID must all agree.
Frozen interior suffixes use pinned chunk coordinates. Full requests and
semantic compaction do not acquire an unproved parent. Exact first-frame
stale-parent error authorizes one full resend after physical join, on the
same carrier; a second rejection, unrelated error or late error remains a
typed terminal failure. The decoder proves the raw completion evidence
without a second terminal DOM parse. UTF-8 proof on sealed immutable text
chunks avoids rescanning frozen wire on repeat socket sends while
preserving validation at arbitrary fragment boundaries.

Actual generated topology and guarded socket/parent-retry TLC tests
passed, including eight targeted deliberate adverse mutants. ABI 58
complete registry TLC: 49 safe checks, 157 expected mutant counterexamples.
Exception-disabled build, CTest 44/44 and 68 focused subscription/Gemini
regressions passed, including 22 new exact parent, frozen cut, stale
retry and invalid-parent cases. Broad subscription/native service/architecture regression: 355 passed, 1 opposite-ABI skip. Full updated registry TLC: 50 safe checks and 161 expected mutant counterexamples. Production subscription access still requires native OAuth.


Endpoint activation retirement milestone (ABI 60): a cold typed Portal
settlement command retires transport carriers outside the selected active
binding, including replaced generations still owing stream settlement.
The resident selects only the endpoint identity and drives the command
through its FF lane; the model's socket owner clears the idle carrier and
active timeout binding without disturbing its frozen projection or accepted
parent book. An already submitted old stream may finish, but cannot
publish an idle carrier after deactivation, even if a later generation
reacquires the same timeout. On HTTP bindings retirement is an honest
no-op with respect to model-owned reusable socket state.

Five new real-loopback activation cases (selected, other idle, other
active, old completion after new carrier, and unmounted selection)
passed. Exception-disabled build, CTest 44/44, 262 subscription/native
model/runtime/architecture regressions (1 opposite-ABI skip), mypy 102
files, and actual amended reuse guard TLC with four targeted
counterexamples passed. Production OAuth and remaining Python LLM
orchestration are still migration gates.

Native access storage prerequisite: introduced a provider-neutral
OpenSSL-backed compatibility codec for the existing Fernet envelope
([format specification](https://github.com/fernet/spec/blob/master/Spec.md)).
The key is move-only, temporary secret buffers are explicitly cleansed
where owned, and malformed/authentication/limit/unavailable outcomes are
typed. Authenticity is checked before any decryption. Standalone
exception-disabled CTest, 14 synthetic Python/native cross-language
tests, 15 repeated test suites and 100 additional large roundtrips passed.
No actual runtime credential was read. This prerequisite does not
establish production auth availability: the secret transaction mechanism,
OAuth policy, native generation integration and pause/resume still need
to be completed.

Native secret transaction prerequisite: the generic file mechanism shares
the portable `secrets.json.lock` fence, authenticates the complete
encrypted record inventory, explicitly migrates configured legacy keys
and legacy plaintext, and refuses malformed/unreadable/ambiguous stores.
Final encrypted updates transfer unique transaction ownership and publish
via exclusive 0600 temporary file, sync, replace and directory sync.
Unrelated encrypted entries remain byte-identical. No provider or OAuth
logic is present in the file component. Eight private synthetic
Python/native storage and fence interoperability cases passed, including
corruption refusal, legacy migration and both directions of a held lock.
The native fixture passes CTest and Valgrind (0 bytes in use, 0 errors).
Async ownership and the actual access policy remain separate obligations.

Model-owned subscription access decision prerequisite: the subscription
image's policy now has independent typed rules for profile/issuer/account
identity, direct scope, reauthorization and usage pause, expiration and
earliest-refresh admission, form encoding to the fixed issuer, exact
rotating-token replacement, terminal-refresh invalidation and resume.
It handles explicit offset-bearing ISO timestamps and numeric epochs,
keeps unknown record fields, and refuses malformed or ambiguous credential
records instead of guessing. Thirty-six native/portable synthetic policy
cases passed in the exception-disabled build, including exact persisted
record parity on successful rotation, all six terminal refresh codes,
post-refresh short lifetime and removed scope. No production OAuth routing
is claimed: the asynchronous transaction and wire operation still need
to own these decisions.

Native transactional access lane prerequisite: a provider-neutral
SecretIo Portal invocation carries acquire/commit/release commands.
The FF owner serializes one exclusive file transaction, bounded
acquisition FIFO and exact monotonic handles. Each file operation loans
shared-decorated exclusive Lease authority to one physical libuv worker;
the authority returns before the owner resumes. External lock contention
uses a bounded FF timer, not a blocked worker or model loop. Generated
SecretFileLanePhase and guarded TLC passed with all six intentional
early-join, wrong-handle and leaked-fence counterexamples. CTest 47/47,
30 repeated asynchronous lane fixtures, and unsuppressed Valgrind
(0 bytes in use, 0 errors) passed. The generic port is ready for the
model-specific access invocation; actual subscription admission is
still gated.

Resident secret capability binding milestone (ABI 61): cold bootstrap
supplies only runtime root and deployment identity; native OpenSSL derives
the exact existing primary and hostname-legacy keys and owns the single
SecretIo file lane. The resident passes this erased provider-neutral
capability to each mounted image. Identity configuration is single-shot,
idempotent for the exact same identity, and refuses a different root or
post-publication reconfiguration. No secret file is opened by cold setup.
The actual subscription request service has not yet bound the capability,
so the three access routes remain gated. Exception-disabled build,
CTest 47/47, 203 focused native/portable/storage/architecture tests and
mypy 102 files passed; the native-derived key was cross-checked on a
private Python-authored legacy envelope.

Native model-owned subscription access (ABI 62): the ChatGPT model
assembly decorates its independently loaded Responses service with the
erased access operation. On generation it acquires the exact profile
transaction, proves expiry/scope/issuer/subject/account, and uses the
generic HTTP port for a bounded issuer refresh if necessary. Rotating
tokens are committed before authorization is returned; terminal refresh
invalidates the record, transient failures never clear it, and concurrent
requests share the file fence so a rotating token is not refreshed twice.
The shape sees only typed headers and an opaque credential binding, never
OAuth rules. The connection epoch is fenced on credential rotation as
well as timeout/model retirement. No Python credential resolution occurs
for these model bindings.

A provider quota failure owns one pending durable pause operation; its
terminal receipt cannot outrun that settlement. Failed pause persistence
has an explicit failed receipt rather than a false paused claim. Resume is
the model service's typed control operation. Structured access evidence
preserves code, status, parameter, request ID and retryability, without
returning raw refresh response bodies. The HTTP transport still knows no
provider schema. A physical first WebSocket frame produces a separate
activity receipt (not an invented HTTP head).

All 22 currently enabled endpoint rows pass cold native direct admission
in a read-only actual-config check, without credential lookup. The three
subscription model IDs (gpt-6-luna, gpt-6.2-astra, gpt-6.2-sol) passed
exact-host private TLS loopback tests with Python authorization, codec,
transport and continuation paths prohibited. The production invoker
exercises actual encrypted record rotation, WebSocket reuse, credential
epoch replacement, terminal quota pause, paused refusal, resume, failed
pause persistence and portable-equivalent wire. The real async runtime
retained-generation path also passed. The TLS fixture exclusively connects
to its local listeners and uses synthetic credentials/certificates; no
external inference or OAuth request was submitted.

Actual complete model registry verification: 55 safe checks, 181 expected
mutant counterexamples. Exception-disabled build and CTest 47/47,
mypy 102 source files. Broad regression had 465 passes and one expected
opposite ABI skip; its single test assertion targeted a metric on the
wrong receipt type and was corrected, with the final 21 dedicated access,
runtime and TLS cases passing. Unsuppressed Valgrind on concurrent refresh
and transaction settlement: 0 bytes in use, 0 errors. This is the native
provider-access milestone, not the final cutover: Python-level generation,
preflight, compaction and cache coordination, the Bunshin raw-wire broker,
and the full end-to-end acceptance inventory remain open.

Native vision projection milestone (ABI 63): endpoint-declared vision
capability is an explicit bound authority. Each of the four independently
loaded shapes renders user images from semantic IR; Responses/Completion
retain the URI, Messages preserves URL versus base64 source and explicit
media type, and Gemini handles base64, percent-encoded data and file URI
media types. The native parser refuses malformed Gemini data URIs and
unsupported image roles before submission. Unknown URI extensions omit
media type rather than guessing; explicit media type is authoritative.
Native frozen L and growing R retain the exact same wire as the portable
codec. Actual production retained-history Responses tests with images in
both L and R forbid Python encoding/materialization, compare explicit and
hybrid marker evidence and verify shared wire reuse and keepalive behavior.

Verification: 12 vision cases, 35 Responses route cases, 300 passed in 112.67s (0:01:52), CTest 47/47 and mypy 102 files.

Native API-key access milestone (ABI 64): the model assembly now receives
only an environment/record identity and typed header rule. With the native
secret capability configured, no Python API-key resolver runs. The model
image resolves the exact environment first or acquires the existing
encrypted native record, waits for its exact release receipt, then
publishes one immutable authorization. The already validated shape is
bound at mount; an invalid shape can never displace a valid generation
while waiting for credentials. A model-owned header decorator above the
dumb HTTP carrier adds the authorized header, rejecting conflicts and
unpublished credentials. Generation, count and compact share that
binding. Concurrent first operations coalesce into one bounded resolution
queue. Explicit credential refresh fences the cached generation and
mounts a new immutable authorization; missing/corrupt credentials cannot
submit provider requests. The native assembly selects the same
environment and secret-reference precedence as the portable resolver.
No raw key is in the Python endpoint plan. The portable credential path
remains only for older images or explicitly unconfigured test/pilot hosts.

Verification: exception-disabled build; 361 focused native/portable
regressions (8 capability/platform skips) before the final header decorator
refinement. Final production cases cover all four shapes, environment
precedence and encrypted store, cached generation and explicit refresh,
missing/invalid/corrupt keys, concurrent lock-fenced first operations,
count/compact, invalid mount rollback, both special model assemblies and
standalone host unload. Actual TLC registry 58 safe checks and 185 expected
mutants, including four API-key publication/receipt/waiter counterexamples.
CTest 47/47 and mypy 102 files; formal inventory checked. Native standalone
host under unsuppressed Valgrind: 0 definitely/indirectly/possibly lost bytes,
0 memory errors; glibc dynamic loader retains 1,966 reachable bytes in four
blocks. The separate interpreter-wide Valgrind run reported CPython
allocation noise and is not claimed as a clean end-to-end run. No real
credentials or external provider requests were used.

Bunshin semantic RPC contract prerequisite: canonical request values now
have a strict symmetric decoder distinct from the permissive historical
record reader. Manager admission shares the existing assignment endpoint
and output-budget authority with the old broker, but semantic operations
carry no provider payload or extra body. Generation, count and compact
have separate typed bounds; exact authenticated run/attempt determines
the logical scope, and no worker-supplied cache/continuation/replay-binding
selection crosses that authority boundary. Replay payloads are not
authorized by this decoder alone. Native broker execution, exact replay
receipt ownership, semantic worker client, auxiliary orchestration and
production routing remain to be implemented. Verification: 29 semantic
contract tests, 38 existing raw broker/role endpoint regressions, 22
architecture checks, and mypy 102 files. No production router changed.

Semantic broker execution prerequisite: a dedicated v3 streaming RPC is
admitted by the existing authenticated role gateway. An explicitly
configured native broker refuses v2 provider wire and worker-supplied
usage receipts; it drives the bound native model's async pull program and
only publishes a semantic terminal after the native stream/attempt joins.
The role-side invoker transfers semantic IR through the lease-owned
sidecar stream, reconstructs typed text/tool/item/terminal updates, and
does not compile a provider projection or decode provider frames. Its
count operation also delegates semantic values. Native standalone count
and compact proposal RPCs are independently typed and tested.

The broker currently proves same-attempt provider replay from exact
Manager-emitted accepted message receipts (message identity, state, parts
and replay), refuses forged/cross-scope replay, and records provider usage
on the Manager rather than trusting the worker. An actual role-gateway
socket and worker LLMRuntime exercised native generation and SSE tool
receipts with the portable codec/credential/transport paths prohibited.
A separate loopback verifies semantic token count and standalone compact
proposal without a generation fallback. The full role migration is NOT
yet enabled: checkpoint-seeded replay, durable scope retirement,
standalone compact transaction/successor validation, typed failures and
cold production selection remain open. Verification: 134 focused
native/worker/portable/architecture regressions and mypy 102 files.

Semantic role restart authority: Manager freezes the digest of the exact
encrypted continuation-input safe point in the attempt pack. A new native
semantic attempt seeds replay only by verifying those bytes, authenticating
the existing checkpoint envelope, and checking the logical session,
workflow and stage before reading its L1 records. A worker cannot choose
the checkpoint or add its own replay authority. No full history checkpoint
is reopened during subsequent rounds. Active attempts retain bounded exact
receipt books; terminal/retired scopes are reclaimed without evicting an
in-flight scope. Native loopback proves new-attempt replay refusal without
the seed and successful continuation with the Manager-owned seed.
Nine encrypted checkpoint/digest/identity tampering cases and 115 focused
checkpoint, role gateway, native and portable regressions pass; mypy 102.
Standalone semantic compact transaction and production mode selection
remain open.

Native-only admission and semantic production composition (ABI 65): the
complete access/vision image now selects a required direct model service,
not automatic Python compatibility. The effective native request policy
normalizes an authored lowest-supported selector into the resolved
configured policy before shape admission, exactly as the portable
compiler now does. Explicit offline stubs and earlier differential
images remain distinct test/control profiles. Unknown production route,
history or extension features fail before submission; encoded projection,
raw provider operations and portable keepalive are refused. This exposed
a previously hidden tool-context satellite defect: an exact call-derived
user reference retains arbitrary plugin metadata in durable L1 but never
grants provider effort, continuity or replay authority. Native history
facts, metadata views, fingerprints and replay guards now agree, including
reserved-looking plugin fields.

The complete native resident composition propagates a required semantic
model mode to the Bunshin Manager subprocess. Its health must declare
the v3 native broker; role workers choose the semantic invoker, not the
provider-frame transport. Manager has its own native owner lane using
the identical native model service/images and keeps the existing
assignment-scoped RPC boundary. Its credentials never enter Python;
endpoint refresh fences the native generation. A role compact transaction
now delegates source preparation, provider compact, exact successor
count and replay sealing to the native-owner runtime; the Manager
authorizes the resulting compact window for the role's subsequent
generation, and rejects raw compact proposals in this composition.
Structured HTTP and native failure evidence crosses the RPC boundary
without raw provider bodies; a genuine rejected HTTP 429 remains
not-accepted, with its typed status/code intact.

Verification: coherent exception-disabled ABI 65 build, 313 focused
regressions (8 expected capability/platform skips), 15 strict and real
default-runtime/Bunshin cases, CTest 47/47, mypy 102 and formal inventory.
The production-shaped role client, real gateway, streamed tool receipts,
native count/compact+successor replay, rejected 429 and restart scope
tests use only isolated loopback providers and synthetic credentials.
The native default integration exercised Manager subprocess startup
with the required semantic service. No live activation or external paid
request. The upper generation/preflight/retry/cache coordination still
requires migration; no completion claim is made.

### ABI 66: typed retry and owner-local backoff

The retry compiler consumes structured lower failure kind, submission extent,
explicit HTTP rejection, access outcome, accepted/semantic fences and bounded
attempt/jitter facts. An ambiguous submission or accepted semantic output
cannot authorize a retry or fallback. Strict native failures without trusted
lower evidence cannot use a message-text heuristic to authorize another
send. The portable compiler remains an oracle.

Backoff is a native owner-lane libuv timer in a constexpr FF awaitable,
with monotonic bounded tickets exported by Portal. The timer physically
closes before notification; the consumer removes its descriptor listener
before exact take. Cancellation (including repeated cancellation), capacity
exhaustion, and abandoned-host drain have explicit outcomes. A live timer
prevents ordinary shutdown. Jacquard owns the Scheduled/Closing/Ready/
Consumed relation; the guarded TLA model checks physical join, exact ticket
and notification authority. The Python invocation facade holds a Lease
capability for the receipt, never an independent timer on the supported
native path.

Verification: exception-disabled ABI 66 build; dedicated retry/loopback
rejection and cancellation checks (20 passed), CTest 48/48, mypy 102.
Actual TLC: 60 safe checks and 188 expected mutant counterexamples.
Combined runtime/provider/role/architecture regression: 397 passed.
The role broker fixtures now bind a single current reloadable package
generation; runtime activation before semantic RPC tests otherwise left
old imported contract classes in the test fixture.
Standalone native host timer driver (elapsed, cancel, overflow, stale
receipt and abandoned timer) under unsuppressed Valgrind freed all
1,380 allocations, zero bytes retained and zero errors. This does not
yet move logical attempt orchestration, length recovery, or upper cache
accounting out of Python. No live activation.

### ABI 67: native logical generation attempt ownership

A direct poll generation may now admit its bounded logical retry contract
once, including the immutable projected request, erased model generation
and initial response identity. Native owner state retains all three across
attempts. The private continuation authority is minted only from an active
binding; ordinary registry calls still refuse new work on a retired
generation. Replacing the endpoint during a rejected attempt cannot
redirect its retry to the replacement. No continuation is issued until
both the rejected lower carrier and the native FF timer have physically
joined. A receipt carries the exact rejected attempt identity and failure
evidence, the next opened identity and wire/marker receipt, or an explicit
terminal refusal. Zero delay in a re-open refusal does not authorize a send.
No retry follows accepted activity or a semantic observation; cancellation
at the delay boundary cannot submit again.

Native retry scheduling uses the owner-local timer completion directly,
without allocating a second consumer notification pipe. Portal exports
typed observations; the Python application-side usage/cache diagnostics
adapter settles each physical attempt once and changes presentation identity
only on an exact native opening receipt. The regular strict async runtime
makes one generation admission. It never calls the portable retry compiler,
timer or provider transport to repeat a direct native generation. The
synchronous compatibility API and the role-side logical retry boundary
still require integration; this is not final LLM-service cutover.

Verification: 26 dedicated Python policy/real rejected-provider
tests, including all four frozen shape projections, exact exhausted attempt
accounting, cancellation, and private presentation after retry. Three
standalone native loopback driver cases prove pinned generation replacement,
cancelled backoff and accepted failure fences; unsuppressed Valgrind shows
zero retained bytes and zero errors in all three. CTest 48/48, mypy 102,
formal inventory and actual TLC (62 safe checks and 194 expected mutant
counterexamples). Combined native/runtime/model/role/architecture
regression 533 passed; additional portable runtime/length/usage/history
oracle 94 passed. Production not activated.

The semantic Manager runtime now admits the entire bounded logical retry
using its trusted configuration. The role may not submit a retry limit and
its invoker explicitly declares Manager-owned retry authority. Typed
intermediate rejection receipts carry only exact attempt identity, reason,
delay and normalized usage; no provider body or frame capture crosses RPC.
The accepted attempt's exact ID crosses the submission receipt. The role
records rejected attempts passively and may not resubmit an exhausted
logical RPC. The existing compact single-attempt metadata remains bounded.

Regression: real role gateway with one 429 followed by streamed tool
receipts, exact identical wire, then three exhausted 429 attempts (five
physical sends total, no second worker RPC) and independent Manager/role
usage counts. 68 role/runtime/contract regressions passed. No live change.

### Native-only cold endpoint composition and external image declaration

The complete native profile no longer constructs a Python shape codec,
provider SDK/WebSocket/HTTP carrier, or live credential resolver at its
cold endpoint binding. It uses explicit refusal descriptors instead.
Native response hooks are data-only image identities; Python model,
provider and endpoint hook files are rejected before any module executes.
Portable hook registries and codecs remain available only to the oracle
and explicit portable compositions. Native terminal diagnostics use typed
lower error evidence rather than importing the SDK for exception probing.

Trusted endpoint capabilities may now declare `native_model` with a local
versioned assembly identity, independent common-strategy identity,
explicit replay contract, host mechanism declarations and opaque assembly
options. Compatible image replacement passes the existing model refresh
fence; changing the replay contract requires an offline history handoff.
The resident ABI remains unchanged. No arbitrary path, Python hook
substitution or failed-image fallback is accepted.

Verification: 477 combined native runtime, provider, role, hook, portable
and architecture regressions passed; mypy 102. A real strict runtime
changed only the strategy image through endpoint refresh and observed
the changed cache marker wire on the next request, without restarting
the core. Untrusted-looking Python hook files were refused without
executing their sentinel side effect. Read-only cold audit of the actual
22 enabled endpoint configuration rows: 22/22 direct, 22/22 native
codec and frame fences; no live secret store read or network request.

### ABI 68: native output-limit recovery transforms and policy

The erased model-service contract accepts a recovery transform over native
immutable response pins and exact attempt identities. Each selected shape
image owns replay surgery and replay joining, including raw-source
preservation; no resident shape switch or Python provider replay adapter
participates. Discarded attempts contribute usage and provider response
counts, never visible parts. Usage presence, anomaly, raw counters and
attempt-ID deduplication are explicit. The native policy computes enablement,
output ceiling and continuation limit and reads the semantic tool-commit
facts from the same immutable response. A strict terminal cannot authorize
Python replay repair by omitting its native accepted-replay proof.

The continuation request preserves the existing frozen L/R projection;
its budget admission retains the resulting native generation input and may
await a native counting effect rather than block the application loop.
Length termination and a closed tool item are not contradictory: the
semantic draft admits LENGTH with call parts; recovery checks the exact
commit inventory and keeps already committed work. A non-LENGTH tool/finish
contradiction is still rejected. The guarded semantic-draft model reflects
that distinction.

This slice does not yet remove the upper recovery transaction/effect
orchestrator or pin the entire recovery transaction to one image generation.

Verification: four real local HTTP shape transforms byte/semantic paired
with the portable oracle, 126 recovery preference combinations, native
disabled/escalate/continue/committed-tool runtime cases with Python replay
and policy paths forbidden, exception-disabled build and CTest 48/48.
The first broad integration run had 1,328 passing tests and nine failures
(eight stale test-fixture class identities after reload, one new dynamic
configuration probe). The fixture now binds current-generation contracts
and configuration is a typed property contract; the post-fix focused
runtime/reload/role/architecture regression passed 178/178, plus mypy
102 modules, formal inventory and actual TLC (62 safe, 194 expected
mutant counterexamples including the revised semantic-draft guard).
Production not activated.

### Native recovery transaction and exact effect receipts

Jacquard now owns the complete recovery decision topology
(Inspecting, sanitizing-only, escalation/continuation budget probes,
awaiting the admitted response, repeated sanitization, merge, terminal
or abort). The C++ value owns immutable response pins and accepted
attempt identities, including discarded escalation accounting. It
rejects stale phase tickets, repeated response pins/attempt IDs and
mismatched sanitization receipts. Portal transfers a single-use opaque
transform command into the FF model-host lane; the application effects
adapter does not assemble response vectors or compute recovery decisions.
The original Python decision loop remains the explicit portable oracle.
The effects adapter still prepares semantic candidate requests and
submits admitted effects; generation-affine native request ownership
remains the next milestone.

Verification: actual guarded TLA model and generated relation, with
seven expected counterexamples for stale-ticket, committed-tool,
disabled-send, bounded-offer, duplicate-send, discarded-count and
missing-fragment mutations; complete registry TLC totals 64 safe and
201 expected mutant counterexamples. Four real shape response fixtures
checked exact transaction receipts, reused capsule refusal, duplicates,
budget rejection, abort and Python-oracle replay/usage. 306 combined
runtime/provider/role/contract regressions passed; CTest 48/48, mypy
102 modules. No production activation.

### ABI 69: generation-affine native recovery effects

A strict native generation may mint a single-use detached recovery
binding only on a LENGTH terminal. The binding retains the original
native request and exact erased image generation, not the endpoint
index's later replacement. Its owner-local physical join guard prevents
transforms or continuation sends before the initial carrier closes.
Each committed continuation permit is exact and single-use; the model
host validates its originating host, endpoint, output reservation,
previous recognized response pin and monotonically ordered ticket.
A subsequent carrier must also physically join before another send or
transform. The selected image validates and transforms only recognized
native response pins. Replacement does not redirect its generation or
replay transform. Unspent commands carry weak lifetime references; native
transaction completion/abort explicitly releases the generation even
if the application receipt survives. The detached binding is a narrow
validated native value at the fd boundary, not an fd or live stream
capability. The response serializer does not persist it.

The current application effect adapter still constructs the semantic
continuation request and invokes its budget preparation/count; these are
not yet owned by the retained generation. This stage proves the native
generation and replay transform binding, not the final recovery/preflight
cutover.

Verification: exception-disabled build; 327 combined runtime, role,
provider and fd/architecture regressions, CTest 48/48 and mypy 102.
Actual guarded TLC (65 safe checks and 208 expected counterexamples);
new counterexamples cover root physical join, replacement generation,
foreign host, unknown prior pin, overlapping carrier/transform and
reused permit. The local two-image HTTP fixture verifies old/old/new
physical routing, refusal before each physical close, one-use receipts,
foreign host refusal and explicit abort/complete release while stale
application receipt objects remain alive. Standalone native C++ recovery
driver under unsuppressed Valgrind observed three expected requests,
6,828 allocations and 6,828 frees, zero retained bytes and zero errors.
No live activation.

### Retained native recovery request construction

The model host now composes each continuation from the exact original
native RequestRef and the latest recognized sanitized ResponseRef.
Escalation changes only the output reservation; a continuation seals
only the new assistant/instruction suffix and joins the previously
sealed active input ranges without revalidating or copying them. L,
detached input and tools stay pinned. The strict generation adapter
submits a single-use permit, response identity and transport control
facts, not the application's reconstructed request. A separate
application budget candidate still exists for now; its count/effect
admission is the remaining owner migration.

Verification: ten shape/frozen-surface cases (two consecutive
continuations each), all four shapes plus the admitted Anthropic
scoped-instruction contract. Exact portable codec JSON parity and
byte-for-byte comparison with the legacy externally assembled
semantic request passed; the Anthropic clear_at row remains in the
cacheable prefix. The strict runtime fixture refuses any recovery
continuation through the external-request generation method. 315
corrected combined regressions passed, CTest 48/48 and mypy 102.
Standalone native recovery-request construction under unsuppressed
Valgrind: 6,819 allocations and frees, zero retained bytes/errors;
physical old/old/replacement URL sequence and continuation instruction
verified. No new state topology; existing verified recovery/physical
binding guards remain authoritative. No production activation.

### ABI 70: retained recovery budget, count and projection

Each retained native generation now owns its exact budget seed alongside
the originating request and immutable L/R pins. The recovery candidate
appends only the new structural facts, preserving the measured boundary,
usage baseline and scoped-instruction visibility. A native FF plan selects
local admission or the bound generation's auxiliary count. Jacquard
tracks the exact candidate ticket through opening, count, physical join,
admission/refusal and consumption. The count cannot redirect through a
replacement route; cancellation, required-count failure, over-budget
and stale candidate receipts cannot authorize a send. Optional count
failure retains the conservative native decision and typed failure facts.
A subsequent send consumes exactly the previously admitted candidate.
Native projection evidence carries the actual L/R lengths and whether its
generation remains current; a retired generation cannot seed a new
keepalive candidate. The strict application adapter no longer compiles,
measures, mounts or projects recovery requests. The admitted instruction
identity is mirrored in the application observer only, pending migration
of cache/keepalive observers themselves.

Verification: 386 combined regressions, 39 final focused regressions, ten shape/frozen-prefix
byte parity cases and explicit/hybrid recovery observer tests; actual
Anthropic count allowed, over-budget and optional-count-failure fixtures
replace the published generation before count and prove the old route
alone owns count and continuation. Exception-disabled native build,
CTest 48/48, mypy 102 modules, formal inventory and actual full registry
TLC (67 safe checks and 213 expected mutant counterexamples).
Native budget driver uses whole-versus-incremental comparison including
scoped instruction expiry, matched usage baseline, required count
physical join and exact candidate consumption. Unsuppressed Valgrind:
82,294 allocations/frees, zero outstanding bytes and zero errors.
No production activation.

### Synchronous native logical generation

The synchronous native runtime now consumes the same native logical
attempt program as the asynchronous edge. Its fd lease waits for the
exact FF poll ticket; the synchronous facade does not loop provider
invocations or start a separate retry delay. Ordered rejection receipts
remain accounting-only. Non-streaming recovery retains the original
discarded-escalation policy. The portable oracle is unchanged.
Verification: 59 native retry/recovery/architecture regressions and
143 portable runtime/failure/model-switch regressions passed, mypy 102
modules. Local HTTP rejection fixtures prove one logical admission with
two or three byte-identical physical invocations; the tests forbid
portable invocation, retry classification and timer re-entry.

### Manager-owned semantic generation and preflight

The authorized role's semantic RPC now invokes the shared native
preflight/retained generation before sending. The assignment output cap
is an explicit trusted input to compilation and recovery (it may exceed
the resident default, but recovery may not exceed the assignment). The
worker does not compile generation policy, perform a redundant preflight
count, reconstruct a LENGTH fragment or issue another logical request
for recovery. The separate advisory preflight RPC also calls Manager's
native preparation. An exact compact-required receipt has no provider
acceptance or usage; its selected budget is retained as completion facts.
Physical success/recovery attempt receipts carry bounded detached usage
and exact identities, never raw provider envelopes, credentials or
diagnostic captures. The Manager's and worker's independent ledgers agree
on the underlying physical attempts, not just the merged terminal usage.
The observer is bound only while synchronously advancing one effect,
because the sidecar is allowed to resume the generator in different tasks.

Verification: 79 native role/recovery/replay/architecture regressions
and 140 transport, ownership, runtime, retry and failure regressions
passed; mypy 102. Four real role-gateway HTTP cases verify independent
preflight, role reservation above resident preference, continuation,
discarded escalation capped at assignment, disabled recovery and
compact-required without provider submission, with portable worker
compiler, budget, recovery, key resolution and codec forbidden.

### ABI 71: native paid keepalive account

The strict model service no longer lets an application KeepaliveAnchor
authorize a paid action or decide renewal, cost, expiry, or hot-only
compaction. A single FF-owned account retains the billing facts and
exact epoch/binding/account identity. Its Jacquard topology covers
renewal admission, success/failure, claim, one-time consume and detached
settlement. Replacing an in-flight anchor detaches its receipt (still
charged exactly once) without giving it credit over the new anchor.
The Python object mirrors detached UI values and retains a carrier
adapter only; mutating its spent field cannot authorize compact.
The cost/profile selection and Responses retained wire carrier still
need migration, as do reminder observations.

Verification: 28 native-vs-portable billing/state parity cases, 124
native carrier/account tests (actual strict direct/gateway Responses
and Messages HTTP cases), 77 retry/recovery/role/cache regressions,
237 cache/Memory/checkpoint/compact/runtime regressions, CTest 49/49,
mypy 102 and formal inventory. The native account phase and guarded
TLC model passed, with six expected counterexamples (unaffordable
send, missing usage, wrong settlement identity, unrenewed claim,
expired consumption and detached credit). Standalone account driver
under unsuppressed Valgrind: 2 allocations/frees, zero bytes/errors.
No production activation.

### ABI 72: exact Responses keepalive carrier

A strict Responses explicit-marker request stages a heartbeat carrier
inside its shape image, using the same sealed wire chunks as the original.
Only its output reservation, unmarked PING row and streaming framing
differ. No semantic request, frozen history, codec or marker planner is
called on heartbeat. The common host admits opaque shape-carrier tickets,
retains the exact service generation and verifies the required original
L access on both prepare and first pull. A replaced L or image cannot
send an old carrier. Hot compact consumes the ticket once and the image
proves the matching final marked prefix before any provider submission.
The existing Anthropic carrier uses the same host ticket contract.
The application owns neither the strict Responses heartbeat recipe nor
its prefix proof; the older semantic reconstruction remains only in
the portable comparison path.

Verification: five strict loopback carrier cases (renew, changed
compact prefix, L retired before open, L retired after open, and
reasoning removed), forbidding compiler and L publication in heartbeat;
283 combined native/cache/recovery/subscription regressions, CTest
49/49 and mypy 102. The prior full account registry completed 69 safe
checks and 219 expected mutant counterexamples; the new exact-carrier
safety model and three expected mutants passed (stale L, stale image,
wrong compact prefix). Standalone native carrier/heartbeat HTTP
Valgrind: 7,410 allocations and frees, zero outstanding bytes/errors,
exact original/PING input verified. No production activation.

### ABI 73: model-image cache lifetime policy and native reminder book

Model assemblies expose a typed, value-returning cache lifetime
descriptor. Built-in images own the exact route/model pricing/reminder
rules; a replacement assembly may return different terms without
rebuilding the resident or shape. The host validates the local image
ABI, calls its descriptor on the FF owner and returns only detached
policy values. The strict application observer no longer executes the
portable pricing/reminder selection. The FF reminder book owns bounded
scope/epoch records, stale and duplicate observation rejection,
recency eviction, token-source distinction, renewal and expiry.
Its estimated reminders never imply actual provider cache evidence.
Real paid renewal remains the separate verified account and retained
carrier.

Verification: 66 exact portable/native profile cases over built-in
images and TTL/override combinations, independent model-image
descriptor replacement, and stale/duplicate/eviction reminder parity.
160 focused native profile/carrier tests and 155 runtime/role/contract
regressions passed, CTest 49/49, mypy 102. The strict Responses
loopback forbids portable keepalive pricing and reminder TTL policy.
Native book/descriptor Valgrind: 29/29 and 1,385/1,385 allocations/frees,
zero outstanding bytes and errors. No new state topology; actual full
registry through ABI 72 completed 70 safe checks and 222 expected
counterexamples. No production activation.

### ABI 74: cold model-image binding policy

The selected model assembly supplies the cache mode, dialect, profile,
marker/economic policy, cache affinity, and model-specific wire controls.
The descriptor travels through the existing FF owner and typed Portal
query, with a bounded detached configuration cache at the language
boundary. Strict cold endpoint construction no longer evaluates the
portable shape/cache binders. The strict request path consumes the image
result; the portable policy remains independent for differential tests.
The core does not switch on a particular model to choose these policies.
An independently loaded fixture assembly returns a different binding
policy without rebuilding the resident.

Verification: exception-disabled ABI 74 build; 150 differential cases plus
one independent model-image replacement case; 363 broader regressions,
341 cold-composition/cache/recovery regressions, five strict live-local
HTTP regressions that prohibit portable policy execution; 49/49 CTest;
102 contract-checked source files. The standalone FF owner/model-image
query under Valgrind freed all 1,494 allocations, zero bytes retained and
zero errors. No FSM topology was changed. The ABI 72/73 formal registry
proof remains applicable; full final acceptance is still pending.

Remaining in the cold request entry: counter/compact/pricing policy
ownership. Native cache-source selection, initial budget settlement,
and complete production-path acceptance also remain open. The resident
has not been activated.

### ABI 75: native route capabilities and context pricing

The erased model descriptor also owns the exact input counting operation,
standalone compact availability/selection, verified physical capacity,
provider maximum input and standard-price boundary. The immutable typed
route receipt is shared by strict runtime preflight/compaction and model
mount construction. Strict endpoint identity composition no longer calls
the portable adapter's count/compact decision functions. The independent
portable adapter remains only as an oracle and portable test path.

Verification: exception-disabled ABI 75 build, 119 additional route
policy parity cases (including explicit unsupported compaction, capacity
caps, pricing override, OAuth/HTTP/WS), 271 descriptor tests in total,
532 focused regressions, 163 broader regressions (8 opposite-image test
skips), 49/49 CTest, 102 checked contract files. The two earlier authored
hook fixture failures were stale `ModelHookRegistry.load` calls; their
updated portable-only fixtures passed independently. The actual 22/22
enabled endpoint configuration rows from the read-only runtime database
selected strict direct native admission and matched the portable count,
compact, pricing and capacity oracle; no credential or provider request
was issued. The independent fixture model image changed compact and
pricing results at the actual runtime entry without portable policy;
Valgrind of the standalone owner/descriptor path freed 1,508/1,508
allocations with zero errors. No new state machine topology.

Initial budget count failure settlement and cache anchor/source
ownership remain open. Production has not been activated.

### ABI 76: first budget count settlement in the native FF owner

The initial retained count now returns a typed count settlement from the
same FF owner that owns its physical auxiliary request. A successful
provider count retains the exact provider measurement. An optional
failed probe produces the existing conservative bound with its original
failure kind, extent, diagnostic and provider evidence; the raw count
port cannot misrepresent the conservative estimate as a provider count.
Required counts and cancellation remain failures. Admission/authority
refusals are not treated as implicit successful probes. The strict Python
preflight observer no longer catches count errors to decide pricing or
fallback, and no longer invokes the separate budget settlement operation.

Verification: six strict real loopback comparisons (sync/async, provider
success, optional 503, required 503), independent portable behavior oracle,
with the Python settlement and portable count functions prohibited. 513
regressions passed, 8 opposite-image skips, CTest 49/49, 102 contract-checked
source files. The native standalone loopback driver exercised both failure
classes, the raw count evidence fence, and checked the wide conservative
integer bound; Valgrind freed 6,689/6,689 allocations with zero errors and
zero retained bytes. Existing HostStream topology unchanged.

Cache anchor/source ownership and final end-to-end acceptance remain open.

### ABI 77: owner-pinned cache anchor sources

The strict model host now retains the exact native projected request and
closed marker/economic anchor coordinate. The FF owner keeps a bounded
source evidence ledger; original writer identity and later provider read
confirmation are distinct. Stale generation, transient scope, expiry and
out-of-order receipts cannot replace or confirm the current source. A
selected compact source is cut from retained native L/active/R ranges and
returned as immutable history/tool pins, not another Python-owned request
body. Native scope safety explicitly refuses possibly expired authored
instructions hidden by a model view. The existing Memory-owned suffix
composer and L replacement contract are unchanged. The strict Python
cache observer no longer retains `_AnchorReadEvidence` or selects from it.
Provider-level cache scope and host-local source acceptance are separate,
including stateless Completion and hybrid Responses. Real paid heartbeat
accounts bind the native carrier token and validate the current permit;
only a successful native renewal can update that source's lifetime.

Verification: eight strict live local Responses/Completion cases (direct
and retained runtime, scope-safe and unsafe), exact independent portable
anchor cut, no source/body materialization during native suffix composition,
transient isolation, later reported read, retirement and original writer
identity. Two hybrid/explicit recovery receipts also passed. 410 joint
cache/keepalive/recovery/Memory/compact/architecture regressions passed.
The deterministic native source book tested stale/duplicate/absent evidence,
expiry and renewal; Valgrind freed all 1,793 allocations, zero errors.
Exception-disabled build; CTest 49/49; 102 contract-checked source files.
No native lifecycle topology was changed; source recency and confirmation
are evidence facts rather than new control states.

The actual read-only runtime catalogue's 22 enabled endpoints passed
strict end-to-end generation through local SSE (19 API-key endpoints) and
closed exact-host TLS WebSocket (3 subscription endpoints), including
native retained generation and native response pins. This test never
uses an actual credential or dials an external provider. Reproduce with
`scripts/verify_native_endpoint_matrix.py --runtime-root <dir>` using the
coherent native build/test environment on PYTHONPATH.

Final local CI and formal suite are running; production has not been
activated. Exact paid compact-claim linkage and final acceptance remain
required.


### ABI 77 final candidate: paid claim and staged composition

The paid compact path now validates the exact economic account and carrier
against a live native permit before issuing any auxiliary request. A rejected
or foreign claim has explicit not-submitted extent; a consumed claim clears
its carrier. The private strict local test verifies both unauthorized paid
operations have no physical submission. The full regression also found a
staged plugin context missing the resident's required native model-service
profile. It now exposes that typed value, and a real staged Bunshin
attachment launches a Manager declaring `native_semantic_v3`.

The complete required profile retains the independent Python implementation
only as an explicitly selected portable/differential path, never as a
production fallback. Channel and tool/plugin control adapters remain Python
where intended, and sidecar authorization and semantic RPC remain intact.
Neither the stable resident nor the transport selects provider codecs or
provider access behavior.

Final source candidate `0148092b8de14d8bab478e45220e7c5ba608b5dd`:
human-format candidate `b40cdfe3e1b81342cfae8e4c986614e02cc5271a`,
exactly the configured clang-format output for all 342 modified C++ files;
346 tracked native source files pass the human-format check. The coherent
ABI 77 release is built with `PAL_NATIVE_MODEL_NOEXCEPT=ON`. Its native
CTest suite passed 49/49, contract mypy checked 102 files, formal inventory
passed, and the actual read-only endpoint catalogue passed 22/22 strict
loopback SSE / closed TLS WebSocket tests. Actual TLC on the unchanged
formal topology checked 70 native safe configurations and 222 expected
mutant counterexamples, plus 161 repository configurations (77 positive,
74 negative, 10 witness). No GitHub CI or push was used.

Unmodified release artifacts passed unsuppressed native Valgrind: resident
standalone 821/821 allocations freed; anchor book 1,793/1,793; real
Responses carrier + heartbeat HTTP 7,419/7,419; all zero bytes at exit
and zero errors. The complete Python-hosted native SSE/tool/result
integration itself passed under Valgrind. Its unsuppressed process-level
report contains 2,664 definitely lost bytes (23 blocks), 1,264 possibly
lost (4 blocks), no indirect losses; allocation stacks are in the
Python extension dependencies cryptography, pydantic_core, rpds, and
the dynamic loader, not the Pal native owners. The import-only
comparison (native extension, Fernet, pytest collection; no round) already
reports 2,440 definitely lost and 1,824 possibly lost bytes, with zero
indirect loss. The integration difference consists of a 160-byte
cryptography type allocation and a 64-byte glibc resize_scopes allocation
from CPython's dlopen, neither a native service allocation. Do not
describe the entire host as leak-free.

Local model-service A/B (same synthetic HTTP/1.1 Completion endpoint,
400 frozen history messages, 5 warmups + 40 measured requests, changing
only R): Python median 425.966 ms / p95 430.746 ms, native median 2.362 ms
/ p95 3.691 ms; current process RSS after the run was 131,324 KiB vs
113,088 KiB. The canonical request digests matched for all 45 requests
(only the omitted default `stream=false` is normalized), and native L
materialization reads were zero. This measures local generation paths,
not remote inference speed or the memory of an entire deployed host.
The 2,000-message variant exceeded the fixture's declared context
capacity and is excluded from the comparison. Reproduce in separate
processes with `scripts/benchmark_native_model_service.py python` and
`scripts/benchmark_native_model_service.py native` on the coherent build
PYTHONPATH. A small 20-message smoke of the committed benchmark produced
matching digests and zero native L materializations (under concurrent CI,
6.356 ms portable vs 1.585 ms native median).

The exact candidate was staged outside the working tree; all 13 native
artifact paths matched build bytes and local shared-library linkage.
Using the production system interpreter with the staged source and
an isolated stub runtime successfully composed the native resident
and a Bunshin Manager with the required semantic service. The final exact
release full local pytest result is 10,756 passed, 183 skipped, zero failed: core-a 3,545/2; core-b 3,561/11; bunshin-a
1,976/70; bunshin-b 1,674/100 (pass/skip). Local CTest, contract and
formal gates above are complete. Only live activation remains pending.


### Live activation receipt (2026-12-05 02:42 UTC)

Deployed the coherent human-format release
`c422fdc1cd3dead0e2e896ae0e9be3613161d78d`, derived solely by formatting
development commit `bc7b32547d6f16ac6470205d1cd7788fd0be28b7`. Relative to
the exact tested code candidate `b40cdfe3`, the release changes only three
documentation files and the independently smoke-tested benchmark script;
all native and Python runtime source bytes and native artifacts are
identical. Both parent and sidecar import and map the staged ABI 77 host,
IR ABI 19 and resident extension from that release directory.

Before externally restarting the service, the resident reported idle,
zero active turns and zero queued messages. Bunshin reported zero active
or materialized roles, zero pending events and zero unexpired leases;
the existing operator-wait workflow was not changed. Restricted backup
captured seven SQLite databases (each quick-check passed), encrypted
resident checkpoint, result snapshots, configuration and prior service
drop-in. The regular systemd restart completed with Result=success,
resident PID 304811 (old 4084437), Manager PID 304817. Resident startup
declares model=true, projection=true, direct=true, model_required=true;
Manager live health declares `native_semantic_v3`. The real `/status`
and control registry (14 commands, including model and refresh) are
available; the startup log contained no error or traceback. The new
resident reports the same active model and no new provider attempts.
No real provider probe was submitted by this release procedure.

The runtime configuration hash and all 22 enabled endpoint identities,
wire and capability declarations are unchanged. Both previous and
post-restart encrypted checkpoints authenticate and validate; the Memory
module snapshot is exactly equal and the runtime identity is preserved
(sequence 31699 to 31701, normal exit/execution state changes only).
The current databases pass quick_check. Existing legacy checkpoint
storage remains selected until explicit migration; no memory conversion
or model switch was performed. The previous coherent release and protected
rollback backup remain available. No GitHub push was made.

This receipt is a post-deployment documentation commit on the development
branch; the verified deployed human release stays pinned to its exact
development parent and is not merged back.

## 2026-12-06: Clang 19 optimized local A/B

Separate Linux build `build/native-clang-o3-native-lto-checked` used Clang
19.1.7, Release `-O3 -DNDEBUG -march=native -flto`, existing checked Lease
(`-UNDEBUG`), identical dependency pins and exception-disabled model targets.
The production GCC build was left on its existing compiler profile. Native
CTest 56/56 and SDK/Unicode preview regressions 227/227 passed on Clang;
the two compiler-portability fixes are explicit nested construction and
typed/width-checked variant visitors, not a semantic change.

Model-service A/B: same synthetic local HTTP/1.1 Completion provider, 400
frozen messages, five warmups plus 60 samples per process, two runs with
reversed engine ordering. Results below are averages of the two run-level
medians/p95s (not a pooled percentile):

| Engine | Median ms | p95 ms | Final RSS MiB |
| --- | ---: | ---: | ---: |
| Python | 428.266 | 434.993 | 127.71 |
| GCC checked Native | 2.202 | 3.150 | 105.44 |
| Clang O3/native/full-LTO checked Native | 2.462 | 3.740 | 103.99 |

All six processes emitted the identical canonical wire digest, and both
Native configurations recorded zero frozen-L materializations. This is a
local generation-path measurement, not a remote model inference speedup.

Whole resident (same checkout, explicit Python rollback vs Clang Native,
real Unix socket and loopback SSE, independent runtime roots, matched
checkpoint history):

| Workload / metric | Python | Clang Native |
| --- | ---: | ---: |
| 20 turns median ms | 67.82 | 63.94 |
| 20 turns p95 ms | 94.05 | 66.85 |
| 20 turns resident CPU s | 1.37 | 0.48 |
| 20 turns settled PSS KiB | 205770 | 181069 |
| 40 turns median ms | 99.13 | 66.74 |
| 40 turns p95 ms | 168.43 | 72.30 |
| 40 turns resident CPU s | 4.13 | 1.09 |
| 40 turns settled PSS KiB | 207376 | 186940 |

Resident-only readings exclude provider, client and external sidecar
processes. The two workloads are different lengths, not repeat estimates of
one distribution. Clang is slower than the existing GCC profile in both
frozen-history trials despite slightly lower final RSS. ELF `.text` bytes
GCC -> Clang: resident 4,158,568 -> 4,296,940; model host 1,396,328 ->
2,060,907; Responses image 844,902 -> 1,230,333. Larger text does not
establish I-cache misses; measure counters before attributing the regression.
No actual activation of the optimized build was performed.

Reproduce from the matching checkout with build directory and source on
`PYTHONPATH`: `scripts/benchmark_native_model_service.py python|native
--history 400 --rounds 60` and
`experiments/native_core/live/benchmark_runtime.py --workload sse
--messages 40`. Run each engine independently and without parallel builds.
