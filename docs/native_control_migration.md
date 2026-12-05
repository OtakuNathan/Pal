# Native human control plane migration

Baseline: development `b7be3b5a`, legacy control behavior as oracle. Keep the
native model-facing tool surface and human-only control namespace separate.
Unknown slash-prefixed user text remains ordinary user input; recognized
commands and structured interactions never become model tool calls. Preserve
existing plugin API, reply route, user scope, source provenance and lifecycle.

## Phases and admission gates

1. **Model access boundary** (current implementation): ABI 80, cold typed
   `user_selected` assembly operation; no shape mount, dummy request or network
   authentication on model selection. API-key/local default access policy returns
   `not_applicable`. Subscription image owns local usage-pause rearm; actual
   authorization/expiry refresh stays at generation admission. Shape service
   no longer has `ResumeAccess`. The current Python selection transaction calls
   the generic intent as an intermediate facade, not a provider-specific branch.
2. Native envelope, trusted ingress classification, native slash lexer; preserve
   actual user/interaction and ordinary-event accounting and route authority.
3. Native control registry, generation-qualified route IDs, FF/Portal dispatch,
   plugin publication/withdrawal and exact joined receipts using the existing
   lifecycle machinery. No new model-visible route or tool capability.
4. Native resident control domain: pending built-in requests, scope/expiry,
   model selection advice + compact + settings CAS, reset/compact/think/status/
   interrupt/log/btw/catalog. Existing SQLite and memory-domain cold I/O stay
   behind typed effects; plugin domain state stays with plugin owners. Only one
   authority for resident selection, no Python state-machine mirror.
5. Remove old routing and built-in transaction authority from strict native
   production path. Explicit Python-core remains the comparison/rollback path.
   Validate native and Python parity, generated Jacquard relation and full TLC,
   local CI, private resident workflow and shutdown with Valgrind. Do not claim
   release or touch the live process before the complete gates pass.

## Phase 1 evidence

The assembly-only access invocation's image lifetime uses the existing generated
ModelGenerationPhase with an owner-anchored retired pin (not an active shape
mapping). `ModelColdAccessSafety` checks the joined reclamation dependency and
rejects an early-unload mutant. A synchronous no-op creates no mounted service.
The Python strict composition requires the new capability flag. Control
selection/reselection dispatches `user_selected`; the old spelling remains only
as a Python compatibility API. Subsequent native transaction migration must
capture configuration generation and exact selection scope, preserve successful
Compact independently of selection failure, and distinguish committed access
mutation, settings commit and delivery outcomes. No live activation.

Local phase-1 checks: full native build (including exception-disabled model
targets, checked Lease), CTest 55/55, focused Python regression 204 passed,
architecture regression 22 passed, both generated relations checked and
cold-access TLC positive/early-unload mutant verified. Standalone registry
Memcheck: zero definite/indirect/possible loss and zero errors. Python fixture
Memcheck: 2,664 definite bytes (23 blocks), zero indirect; 2,360 bytes (19
blocks) independently reproduced by import-only cryptography, 64 bytes from
glibc `_dl_close_worker` during assembly unload, and three 80-byte unresolved
records. No invalid memory accesses reported. Do not interpret this as
whole-process leak freedom; repeat private resident Memcheck at final acceptance.

## Phase 2 (ingress grammar slice)

The native Portal exports `is_control_candidate`, `lex_control_text` and
`lex_explicit_control`; production native composition requires the feature.
ASCII case normalization, Unicode whitespace, quoting, escapes and the
legacy malformed-quote whitespace fallback are native value operations.
Non-ASCII unknown-command lowercasing uses the existing interpreter Unicode
codec at the Portal boundary. This is stateless lexical processing, not a
resident lifecycle transition. ChannelRuntime calls the classifier only for
channel user/explicit-slash envelopes, before user IR compilation. Reply
targets and routing scope remain outside the grammar.

The Python command registry and action dispatch still own routing in this
slice. Do not claim native command admission or built-in control transactions
complete yet. Native/legacy comparisons cover raw and structured invocations,
Unicode, quoted/raw suffixes and 500 generated inputs. The private runtime
fixture exercises a slash command intentionally presented as plain user text.

Local validation: native full build, targeted ingress/control/transaction/plugin
regression 139 passed (including the private runtime startup/turn/temporary
dialogue/shutdown), architecture checks 22 passed, mypy 102 source files
passed. No release activation.

## Phase 3 (route membership slice)

Human command aliases, interaction keys and action names are separate tagged
namespaces in one native contribution. Publication stages the existing
Jacquard RegistryAuthority, checks the complete contribution, and commits its
mount and keys together. Exact mount/slot receipts survive parsing and are
checked again at action admission; a queued old command cannot run a replacement
handler. The Python owner retains callback payloads and compatibility catalog
projections, not the strict route selection decision. Existing lifecycle gate
still fences callback execution.

Native/legacy control fixtures: 143 passed, native registry-specific 2 passed.
The generated `ExecutionMountPhase`, mount and registry composition passed
TLC; `HumanControlRegistrySafety` verifies atomic membership and exact pin
dispatch, and the deliberate stale-dispatch mutant violates NoStaleDispatch.
The catalog projections and native event-envelope ownership remain further
migration work.

## Operator regression gate

The December 5 strict-route failure was reproduced against a read-only
checkpoint: one of 16 restored turns could not produce a retained native
batch because an authenticated Skill context carried owner-local metadata.
The materialized route also refused the text-checkpoint metadata. After
scoping those satellites to their actual IR message contracts, all 16 turns
and all 104 individual messages passed offline strict admission. No live
history modification, authentication, or provider request was performed.

Effort settings now obtain their allowed vocabulary and chronological
transition relation from the selected model image. The history mechanism
does not infer policy from provider or shape. The real socket dogfood in
`test_native_operator_dogfood.py` runs both native and portable residents
with identical loopback provider traffic: ordinary generation; multiple
Responses effort changes; three cross-shape model switches (semantic Compact
and confirmation); Anthropic chronological effort; GLM/Gemini deferred root
changes and post-Compact generation; graceful checkpoint/shutdown. Verified
2/2 (33.84 seconds); the strict runtime never enters the portable SDK.
A model-selection follow-up now rebinds only the validated human step's
reply handle, preserving the scope and draft identity. This catches a real
socket dead response from the old request ID that the old tests missed.

The binding-policy matrix covers all 22 currently configured model identities
with provider-documentation references in native_model_development.md.
Focused control, history, model and policy tests: 645 passed. Release and
complete migration gates remain separate.

## Pending drafts and selection commit

Native pending controls own scope/kind membership, monotonic exact tokens,
request identity, deadline, execution state and model confirmation. Python
retains delivery payloads only, and schedules exact native timer callbacks.
The model draft stage is projected for UI rendering, not mutated by strict
Python execution. Replacement/expiry cannot consume an executing or newer
draft. Context invalidation retires exact sensitive tokens.

The selection commit owner receives typed access, transport retirement,
settings CAS, durable commit and publication receipts. The existing SQLite
transaction is a cold effect. No process-visible setting is changed before
the durable commit. A failure after access rearm or transport retirement
preserves and reports those settled effects; a completed Compact or committed
settings write is never described as rolled back. Portable settings
transaction remains the oracle. Native PendingControlPhase and
ModelSelectionCommitPhase are generated from Jacquard, checked with full TLC
and guarded composition models; stale-token, early-expiry, expired-entry and
CAS-conflict mutants produce the expected invariant violations.

The private four-shape native/Python socket workflow has been rerun across
the draft and commit owner changes; separate tests cover renewal, stale
callbacks, replacement and injected durable write failure.

## Native envelope, catalog and retained switch advice

The resident native owner generates exact event references and classifies
typed ingress provenance before the user-turn IR path. A slash/interaction
requires the channel envelope and matching event kind; internal control
actions require the control source and typed action payload. An untrusted
control-shaped event is explicitly refused, not dispatched. Ordinary events
retain the existing resident mailbox ordering. The Python channel adapter
carries payloads and replies but defers raw human command classification to
native in strict mode.

The strict command/action registry now uses native route IDs and mount/slot
receipts rather than a second Python name-index or lock. Catalog projections
are detached metadata for presentation. Python retains callback payloads and
plugin lifecycle effects; the portable registry remains the comparison path.
Retained-history switch budget and compatibility advice are native value
calculations; unavailable retained advice in strict mode is explicit, not a
request to materialize via the portable generation route.

Cold handler bodies still call the existing resident domain operations for
Compact, reset, status, log, interrupt, temporary context and plugin actions;
the Python adapters carry domain effects and replies. This migration does not
claim that all those effects, SQLite, channel delivery or plugin internals
are now implemented in C++.

The final socket workflow also includes opaque Responses reasoning, Anthropic
thinking signatures and Gemini thought signatures, plus exact stable Responses
prefix and tool-surface checks. It passed on both private residents. Full
native CTest: 56/56. The standalone human control owner builds with
`-fno-exceptions` and passes Memcheck with 35 allocations/frees, zero bytes
in use at exit and zero errors. Native private resident dogfood under Memcheck
also completed, with no invalid memory accesses or indirect loss; the tool
reports 2,600 definite bytes and 9,056 possible bytes in dependency/loader
allocation stacks (cryptography, pydantic-core, rpds and glibc). This is not
a whole-process zero-leak result.

## Local acceptance receipts

* All eight top-level TLC groups passed (161 effective cases, seven retired
  inventory entries); all 19 native TLC check scripts passed, including the
  376 expected mutant counterexamples.
* Four Python test batches ran: core-a 3,557 passed/2 skipped, bunshin-a
  1,933 passed/91 skipped, bunshin-b 2,017 passed/89 skipped. Core-b initially
  had 3,625 passed/11 skipped and two rejected configurations in the anchor
  fixture: it declared reasoning off for GPT-6.2 Responses. With the fixture
  using the admitted low level for Responses (and retaining off for generic
  Completion), all eight anchor cases passed. No production logic changed
  for those failures. Effective aggregate 11,134 passed/193 skipped.
* Portable resident socket dogfood under Memcheck passed (131.59 seconds),
  producing 2,480 definite and 9,656 possible bytes in dependency/loader
  stacks, zero indirect and no invalid memory access. Native dogfood passed
  (125.43 seconds), with the dependency findings listed above. Neither
  whole-process run is claimed to be loss-free.
* The domain contract type check and 22 architecture-boundary tests passed.
  No online-provider credentials or live conversation mutations were needed
  for the comparison: real resident/socket/CLI and real model images were
  exercised with deterministic loopback HTTP provider responses.
