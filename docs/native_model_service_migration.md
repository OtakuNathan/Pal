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
- [ ] Independent runtime-loaded shape, common-strategy and model factories;
  generation pins cover the full logical turn, native typed errors and
  retirement/drain. No runtime model/shape decisions in the resident.
- [ ] Native preflight and generation from the owner-pinned L/R and frozen
  tool surface, including budget, exact count, original/effective replay
  guards, acceptance, cancellation, same-endpoint retry and length recovery.
- [ ] Native cache policies: implicit/disabled, hybrid, explicit S/T + tail
  (52 on verified routes), Anthropic economic anchor/frontier. Verify actual
  marker sites, wire bytes, usage presence and admission/acceptance receipts.
  Retain local projections independently of provider TTL. Preserve scope
  isolation, reminder estimates, bounded paid keepalive and hot-only
  compact claims. No fabricated cache hit.
- [ ] Native standalone compact and semantic checkpoint, source selection,
  schema validation and successor count; memory alone commits L replacement.
  Incompatible route/model replay requires explicit source handoff.
- [ ] Native model-specific request controls, DeepSeek response hook,
  Gemini interaction continuation, Responses WebSocket continuation,
  OAuth refresh/usage pause, provider evidence and error fidelity.
- [ ] Resident, BTW and all production model callers including Bunshin use
  the same native service. Retain sidecar process and RPC authorization
  boundary; transfer semantic IR, not provider wire. Keep Python business
  plugins/control UI and test oracle out of inference execution.
- [ ] Remove Python production compatibility and independent provider-call
  entrypoints. All 22 existing enabled endpoints must pass native admission,
  loopback provider and end-to-end path tests. Do not infer success solely
  from a shape image existing.
- [ ] Compare observable parity with Python for every operation, including
  exact compatible prefix/cache effects, accepted replay, typed failures,
  missing usage, reset and reload. Full local pytest batches, CTest,
  contract checks and actual TLC with relevant negative mutants; no-exception
  build, Valgrind and performance measurements. No GitHub pushes.
- [ ] Derive human-format release from exact development commit. Externally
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
