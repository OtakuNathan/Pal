# Resident native cutover contract

Target: the resident runtime's control plane and scheduling ownership live in
C++, rather than delegating their decisions back to a Python resident. Existing
Python business owners may remain behind narrowly typed effect contracts;
migration of their IR or computation is a separate, evidence-driven choice.
The isolated executable is the migration harness, not the deployment entrypoint.

## Fixed boundaries

- **Flux Foundry** is the resident executor and async orchestration foundation.
  Use its execution/continuation primitives for native asynchronous work; do not
  introduce a second resident scheduler. A Python coroutine may run on its
  owning interpreter loop and return one typed completion to FF.
- **Jacquard** owns declarative state/event topology. Business guards, payload
  invariants and effects are modeled separately when needed; generated TLA+
  structural checks do not claim to prove arbitrary C++ guards.
- **Portal** supplies typed cross-language and RPC boundaries. Runtime scheduling
  and domain semantics are not Portal responsibilities. Owner-local references
  are preferred to moving full prompts, model streams or Python objects across
  the boundary unnecessarily.
- **Sidecars remain separate processes**. Resident-to-sidecar interaction stays
  RPC-only; never embed sidecar implementation, import its private runtime into
  the resident, or bypass its RPC authority. Portal typed RPC can be used for
  native resident clients while preserving the existing service contracts.
- C++ is contract-first: explicit ownership, typed outcomes, stable identities,
  bounded admission, and a defined cancellation/close disposition precede an
  implementation. JSON at an IR boundary is acceptable where a typed contract
  defines the schema and ownership; it must not become a second business IR.

## Cutover sequence and evidence

| Area | Current implementation / remaining admission condition |
| --- | --- |
| Native scheduling | FF/libuv resident and generated Jacquard phase graph own chat, background, source/dispatch work, timer callbacks, exclusive control claims, reset, temporary-turn admission and shutdown. Native deadlines and exact receipts are joined on the same executor. The Python owner holds domain effects, not an independent resident scheduler. |
| Shared ordinary effects | `NativeRoundEffects` now runs the existing `AgentTurnRuntime`/`TurnExecutor`, real Execution, Memory, history and channel effects asynchronously via the live native transport without constructing a Python resident or turn program. Keep extending semantic parity, including compaction, provider failure, full output and lifecycle behavior. |
| Memory, output and recovery | Keep existing L1, history and channel authority; complete semantic parity for interjection, tool context, local reply acceptance, interruption, durable cuts and restoration. The isolated `Generate`/`Accept` split must never publish an abandoned contribution. |
| Full resident features | `NativeCoreHost` mounts the actual `CORE_CONTROL` and bound package observation source. Manual compact, model-change transactions, reset and `/btw` take native leases; the temporary turn runs a second transient native resident, with borrowed read-only business services. Existing module-generation and registry lifecycle effects remain on the owner loop. Older third-party callers handing native admission an arbitrary Python turn program are explicitly unsupported; typed observations are the replacement. |
| Production integration | Both paths share bootstrap/runtime configuration, history, provider and sidecar RPC contracts. `pal run --native-core` requires the extension; an explicit native wheel selects native with plain `pal run`, while `--python-core` is rollback. A portable wheel without the extension still selects Python. Production path and private startup/stop are exercised without touching a running resident. Strict isolated differential mismatches still require investigation before rollout against real workloads. |
| Performance | Compare individually running native and Python resident paths on identical work, measuring local dispatch/settlement latency, CPU, idle/peak PSS and crossing costs. Do not interpret combined differential-process PSS or unmatched workloads as savings. |

Do not mark the migration complete because the isolated chat executable builds
or because local developer tests pass. Both complete behavior and ownership must
be verified at the production entrypoint. The existing strict evidence reader
and comparator continue to expose genuine mismatches; evidence never fabricates
observations only to achieve equality.

## Production bridge status

The fixture's synchronous interpreter owner cannot serve as the production
event source loop: it blocks while waiting for a fixture call and does not run
channel or module coroutines when idle. The production bridge needs a different
transport for the same typed effect contract, not a second turn program.

The opt-in `_pal_native_resident` Portal extension now uses a bounded native
mailbox between FF and the Python business owner with a descriptor wakeup (no
polling and no GIL acquisition on FF). The owner loop receives ticketed effect
attempts and returns one terminal, with a distinct attempt identity even for a
known close retry using the same ticket. The same mailbox delivers cancellation,
background admission/join and coherent view changes. Stop quiesces FF while the
owner continues to settle effects; joined teardown does not wait for Python with
the interpreter locked. `NativeRoundEffects` adapts the resolved production
services instead of building a second turn program.

One-shot timers now use the same native FF/libuv owner loop, with native
deadline and cancellation capacity separate from turn ingress. A Portal timer
notice retains its slot until its callback is consumed or withdrawn on the
business owner. The Python scope registry holds only callbacks and exact
module-generation guards, not a deadline heap. `ControlRequests` now depends
on the timer scope and delivery contracts rather than on `PalCore` or its
`MainLoop`. The resident's built-in event sources expose optional bounded
drain capacity without changing the legacy plugin source API or sidecars.
`owner_work.hpp` defines the separate typed scan/dispatch/callback contract.
The joined FF-owned lane coalesces producer readiness, reserves batch capacity,
and dispatches one exact event or native timer callback at a time while the
turn effect lane may independently await. Raw user references count in the
native admission check; the `more` and `unscanned_users_possible` observations
are distinct. `ClassifiedEventSource` is an optional typed declaration for
ordinary-only producers, so even a one-slot source queue can admit an actual
background job. Native retains the same refused-full user reference without
rerunning business preparation; control and timer work can pass it. The
original event and callback business effects execute only on the Python owner
loop, not on FF. Legacy overflow remains unoffered owner-local data until
native capacity is supplied. Stop returns unissued references, joins the active
owner operation and consumes the timer dispositions before the stopped notice.

The live turn contract includes typed automatic `Compact` effects for both
preflight and generation-budget advice. Native counts installation generations
and controls retries; Memory retains its atomic installation, projection and
history authority. The fixture-only port deliberately does not synthesize a
compact. Stop at a sealed batch ends that batch's publication authority before
the next generation. Native manual context-change admission uses its own exact exclusive claim.

Native control claims give idle operations, manual context change and
memory maintenance an exact exclusive hold rather than a mutable barrier
name. The Portal broker withdraws cancelled caller claims and joins matching
release receipts. `NativeControlTransactions` runs the real manual compact and maintenance
token effects under native authority. `NativeCoreHost` mounts these services
and uses the real `CORE_CONTROL`, including the full set of resident commands.
Native reset takes a quiescence claim, joins the old turn and owner handler,
then invokes the existing Memory/history reset, retaining its exact release
even if the initiating UI coroutine is cancelled. Temporary turns have an
independent native slot and transient resident; they do not mutate main L1.
Startup arms native deadlines but withholds service ownership until recovery
and channel startup settle. Shutdown joins native effects before disposing the
real service owners and checkpoints the resident state.

The live production host owns no `MainLoop`, `TurnManager`, Python turn
program or Python admission queue. Module registration and business callbacks
stay on their owning interpreter loop. Preview deltas have no canonical L1 or
tool authority; a terminal stream carries its own local update receipt, not a
fabricated ordinary reply ID. Hard budget/provider failures return typed
explanations without accepting a failed draft.

The production package offers a native wheel build with a versioned Portal
contract. See [live/README.md](live/README.md) for build, isolated verification
and rollback. A real installed runtime must not be replaced or restarted as
part of a development test.
