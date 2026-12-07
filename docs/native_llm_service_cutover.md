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
