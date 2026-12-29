# Common native model service and external shape images

> Historical pilot flag names in this document refer to explicit differential
> test inputs. Default Native startup rejects ambient pilot overrides;
> they are not runtime configuration switches.

**Current architecture and secondary-development guide:** [Native Model module: design, extension and acceptance](../../docs/native_model_development.md). It describes the ABI 79 / IR 21 baseline, composition, type erasure, projection/DFA, Jacquard, hot replacement and test gates. The remaining sections of this README record the historical migration and earlier ABI milestones; use the guide and current code for new work.

The four shape images and their offline codec/image regressions can be built
and tested independently of the resident. See [standalone shape module](shapes/README.md).

### Optional Limited C++ check for Compact admission

Use an independent Linux build with Clang and LLVM 19.1.7, CMake 3.27+
and a local Limited C++ v0.3 checkout. The example uses Jacquard from
an existing native build and the matching Clang headers extracted by
Limited C++'s verification script. Omit `CLANG_HEADERS` when those headers
are already installed in LLVM's include directory.

```bash
jacquard=$(sed -n 's/^PAL_NATIVE_JACQUARD_INCLUDE_DIR:PATH=//p' build/native-release/CMakeCache.txt)
cmake -S src -B build/limited-compact/mini -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++-19 -DCMAKE_BUILD_TYPE=Release \
  -DPAL_NATIVE_BUILD_APP=OFF -DPAL_NATIVE_BUILD_TESTS=ON \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR="$jacquard" \
  -DPAL_NATIVE_LIMITED_CPP_DIR="$PWD/../limited_cpp" \
  -DCLANG_HEADERS="$PWD/../limited_cpp/build/sdk/usr/lib/llvm-19/include"
cmake --build build/limited-compact/mini --target native_checked_compact -j 2
ctest --test-dir build/limited-compact/mini -R '^native_checked_compact$' --output-on-failure
```

With IR and HTTP enabled, the targeted check links the checked object
into the model host. In the [full strict build](../README.md#limited-c-migration)
the model host compiles admission directly with all its normal build guards.
The standalone driver still exercises the small independent target.
Leaving `PAL_NATIVE_LIMITED_CPP_DIR` empty keeps the normal toolchain.
The existing Jacquard relation and TLC checks still apply.

### Passive inspection in an installed dialogue

Model Host SOVERSION 169 adds ordered public endpoint summaries to the
successful catalogue commit receipt. Rebuild the host and its consumers
together. No endpoint image API changed. The candidate owns the summaries
until publication. A refused refresh leaves the prior observation intact.
Older explicit fixture declarations with no public presentation leave the
field absent. A missing field cannot stand for an empty inventory.

The catalogue summary also carries the resolved cache dialect and the
fixed decision for implicit or disabled caching. Explicit and hybrid
decisions come from the shape's generation-open evidence. The model
projection retains only decision and breakpoint labels. Anthropic reports
both economic tracks. No cache key, prompt span, message identifier or
fingerprint is copied into status. A missing explicit receipt remains
unavailable. A plan is not evidence of a provider cache hit.

The resident serves `inspect_llm` through indirect tool dispatch. Dialogue
checks the current generation before joining the public summaries with
its observed selection, effort and committed usage. The requested level
comes from the settings receipt, the applied level from the latest
matching history pin and the root from the active generation projection.
Only inspection projection in `inspection.hpp` defines the returned model
fields. The tool never launches a model request, probes an endpoint or
opens the settings database. A newly enabled endpoint with no committed
usage reports `not_recorded`. Missing usage is reported as unavailable.

### Independent ModelHostPort consumer

With `PAL_NATIVE_BUILD_IR=ON` and `PAL_NATIVE_BUILD_HTTP=ON`, the
actual `pal_native_model_host` service is available without
`PAL_NATIVE_BUILD_LIVE` or the CPython extension. Its public native
consumer contract is `pal_native/model_host_port.hpp`; the method
inventory remains the single `model_host_port.def`. The host library
publishes the same IR dependency and ABI to independent callers. The
Python edge, when enabled, links this exact shared target rather than
selecting a different implementation.

The standalone `native_model_host_driver` also consumes that actual
port, and no longer compiles a second ModelHostLane or request-policy
translation units. Its synthetic provider fixture prepares a committed
catalogue generation, seals a native ActiveInput, obtains a typed
catalogue budget/retained request, and opens the existing shape using
the exact retained input identity. A stale catalogue or missing
measured active pin refuses before provider submission. The wire fixture
verifies the exact user text and output token policy and the terminal
response identity. It exercises an ordinary model-only turn with no
tool execution, provider credentials, Python model runtime or JSON
request construction on the native caller side.

The native port also exposes `begin_native_async(ModelAsyncInput)` /
`take_native_async(ModelAsyncTicket)` for consumer-lane operations:
catalogue preparation, retained generation, typed observation, cancel,
close and qualified acceptance. The blocking compatibility entry points
and native asynchronous entry points use the same preparation,
measured-prefix/catalogue admission and shape operations. The native
consumer does not enter BlockingReplies for these calls. Its owner
awaits the wake descriptor on the existing libuv/FF lane and consumes
the exact host-incarnation/slot/ticket receipt. For an opening using the
logical poll mode, the native observer supplies that same mode; no
Python per-stream poll descriptor is created.

Channels are lazily provisioned up to the host's configured capacity and
reused only after both the consumer take and the producer's final-access
release. Each uses the existing generated ModelObservationSlot relation,
one SPSC receipt and wake pipe. Queue refusal creates no operation and
no later receipt. Semantic failures retain their typed outcome and
submission extent. A foreign owner or stale/foreign ticket cannot take
another operation's result; shutdown reports outstanding unjoined
receipts rather than claim success. Destruction reports an abandoned
receipt only after the physical producer join.

The native libuv consumer exercises ordinary and SSE generation,
capacity, stale catalogue and measured input refusal, cancellation,
terminal join and explicit lost-consumer disposition. The companion
NativeOperationReceiptSafety model checks bounded reissue and the
shutdown guard using the generated slot relation, including a mutant
that admits a new ticket before producer release.

The asynchronous port also carries a typed ModelControlInput/Result
variant for actual settings/configuration, effort, read-only catalogue
switch assessment and confirmed selection. These operations share the
same implementation and physical receipt contract as the existing
compatibility entry points. A retained catalogue preparation may require
the admitted active route. The host SONAME 130 introduced control and retained preparation layout
changes. SONAME 131 adds the cold catalogue source and bound retained
opening. SONAME 132 binds the selection access source and adds the
exact bound selection command. SONAME 133 adds typed cold endpoint
declaration inventory from the actual model SQLite owner. SONAME 134
adds the compiled native cold policy inventory. SONAME 135 adds
persisted catalogue publication and exact bound route lookup. Image ABI
93 adds the optional typed cold binding plan from the selected assembly;
IR SONAME 32 and semantic IR layout are unchanged.

For a catalogue-bound mount, the exact catalogue owner/generation/digest
and immutable mount source identify an idempotent binding. The host
derives the converter's accepted same-shape replay identities and eligible
aliases from the committed catalogue policy, the same source used by
switch advice. Conflicting authored replay options refuse before mount
publication or submission. Identical warm mounts reuse the existing
generation, rather than decoding the cold configuration again. Legacy
explicit mounts without a catalogue retain their existing contract.

An independent catalogue consumer requires a bound immutable mount source
per entry. The candidate checks source endpoint/model/shape, structural
fields and replay options before committing the catalogue. Native
ordinary retained generation carries only the measured seed and projection;
the exact current catalogue pin supplies its mount on the Model lane.
External explicit mount requests carrying the same catalogue identity
must match that source. This shares the ordinary retained generation
path and existing lazy SO publication rather than creating a second
transport/shape entry. Actual image admission is still the registry's
responsibility. Persisted catalogue compilation also checks the actual
shape/common strategy descriptor identities before publication. The old explicit unbound fixture/edge contracts remain.

A fully bound candidate also carries the existing cold access source.
It must refer to the same assembly, endpoint, model, URL and shape as
the mount. The bound selection command carries a catalogue binding,
expected active route, desired level and timestamp only; the Model
lane looks up the actual source and invokes the same SO access and
SQLite selection transaction as the compatibility path. An explicit
access descriptor on an already bound row must match exactly. The host
does not resolve credentials in the catalogue or interpret access
profiles. Actual access behavior remains the image's contract.

The native cold `read_endpoint_declarations` port uses the existing
SQLite settings owner and ordered row contract. It returns a complete
typed inventory or a field-specific refusal, never a partial candidate.
Identity, declared capacities, normalized level/modality arrays and
the data-only image/replay-alias declarations are validated. The raw
persisted row remains exact; public catalogue/discovery-only members
are not converted into wire JSON or allowed to affect request policy.
All other capability members are parsed intact for the actual selected
image. Out-of-range active policy numbers refuse; opaque discovery
numbers are retained lexically, including values outside double range.
Invalid grammar and duplicate top-level capability keys still refuse.
The operation performs no provider access, credentials resolution,
settings write, mount or catalogue publication. Image-specific strategy,
access, transport/shape constraints and physical budget policy remain
the actual image/assembly contract. The next composition step consumes
these declarations to construct the bound native catalogue.

The actual `read_endpoint_policies` port consumes those declarations
on the Model lane. The cold deployment supplies explicit registered
shape/assembly/common-strategy artifacts (logical identity, trusted path
and revision). Host SO ABI 140 additionally admits the explicitly
declaration-authoritative query mode: the trusted deployment supplies
one CA/direct transport policy and no endpoint selections. Every enabled
row must contain an explicit logical image declaration, and the shape,
assembly and strategy identities must be present in those registries.
In the original explicit-selection mode, a persisted image declaration
must agree with the selected registration. The modes cannot be mixed.
No DB-derived path or implicit assembly fallback is used. Both forms
compile to exactly the same policy/replay digest for equivalent input. The actual selected assembly's existing
strict `describe_binding` and typed descriptor validation produce
the policy. The loaded image descriptor's identity must equal the
registered logical assembly identity before construction. Its real route capacity and effort vocabulary are checked
against the declaration. A missing registration, image ABI/entry
refusal or invalid policy returns no partial inventory. This read opens
only the declared trusted image descriptors, not an endpoint transport
or access stream. The actual composed registry binding still validates
the executable images and service construction again.

The durable replay origin uses the legacy exact Python JSON/ASCII/SHA256
encoding, including the later explicit image replay contract when
present. The native policy stamp binds the effective typed endpoint
data, selected artifact identities/revisions and actual descriptor.
The separate exact declaration stamp detects raw DB changes, including
opaque discovery and display data, without invalidating semantic policy
identity. The published catalogue stamp additionally includes the exact accepted
replay binding inventory and aliases. Both actual SO policy and the
complete declaration are frozen before the existing publication effects.

For persisted native startup, the selected assembly's strict
`BindingPolicy` contains an optional typed `BindingColdPolicy`, including
mount options, access source, instruction/history capabilities, recovery
settings and any reviewed cross-model replay family. Built-in model
strategies construct the existing access-reference and cache options
inside the image; actual secret resolution and transport remain the
existing service behavior. No model-name or provider branch is added to
the common catalogue compiler. The native compiler combines exact
same-service/model replay identities and signed-off image families
with matching access and contract identity; registered endpoint IDs
take precedence over historical aliases. The common compiler creates
the typed budget, generation, cache, recovery and public metadata facts
and mount/access source. It uses the same existing catalogue prepare,
retire and commit mechanism; stale generation or any incomplete image
or policy candidate refuses without partial publication.

`configure_persisted_catalogue` is an actual cold Model host operation.
It admits only enabled DB rows. `read_catalogue_binding` returns the exact
committed owner/generation/endpoint/digest to a native consumer without
exposing image paths, credentials or reconstructing request JSON. The
private independent Dialogue owner configures its existing secret
store, reads the persisted catalogue, captures settings and consumes
this binding. Actual ordinary text generation, explicit model/effort
controls and encrypted restart are exercised without Python.
The old explicit mount/edge entry points remain for the separately
existing compatibility composition; startup of the full production
Resident remains a separate gate.

Model-host ABI 145 adds `SnapshotCommand` / `SnapshotReceipt` to the
typed host port. The existing settings Store validates a unique nonempty
key set and an optional unique subset of writes before opening SQLite.
A read observes a single transaction. A patch captures the original
values, applies all writes, reads the actual resulting values (including
trigger effects) and settles the commit before returning either snapshot.
It refuses invalid storage text before committing; errors expose the
existing rollback/cleanup extent and no successful partial snapshot.
The same FF lane and Portal conversion serve the Python plugin facade.
The command is generic literal settings storage, not a model, tool or
plugin-specific policy. No independent transaction can escape from a
staged compatibility batch.

The remaining outer model and resident startup/turn composition is
still separate migration work. A successful native port fixture is
not evidence of the full independent resident graph.

The one schema is `include/pal_native/model_service.def`; `model_import.inc`
projects its methods onto Portal's asynchronous contracts. Every shape uses the same typed Generate, Next, Cancel,
Close, Compact and Count methods. A new shape supplies a Portal backend and
its IR converter, plus bound endpoint/model configuration. The resident
never dispatches a model name or shape through a central switch.

The composed model ABI (introduced before the ABI 79 baseline) mounts an explicit model assembly image,
shape image and common-strategy image. Their C descriptors are validated
before the detached candidate binds; exception and Lease-checking mode
bits must match. The registry pins all three executable images in one
generation. ABI 110 binds the assembly through four required typed functions
for construction, cache lifetime, binding policy and explicit access selection.
Registry queries call the descriptor directly without allocating an assembler.
The binding consumes a move-only ShapeFactory and a
read-only owner-lane StrategyAccess. The strategy image's stateless policy
has image lifetime, not per-request ownership. The service and all retained
projections release their read capabilities before any image unload.
No direct shape retry follows a failed composed mount.

The endpoint's trusted capability metadata may select its native model and
common policy images without changing the resident. For example:

```json
{"native_model":{"assembly":"example_assembly_v2","common_strategy":"common_strategies",
                 "replay_contract":"example-v1","features":[],"options":{}}}
```

Names refer to `pal_model_<identity>.so` within the trusted image root, not
arbitrary paths. Use a new artifact identity for a new image; do not replace
an already loaded file in place. A replay-contract change requires the
existing offline handoff/compact fence; replacing a compatible assembly or
strategy retains the contract. Model-specific `options` pass through as
opaque assembly options, to be validated by the model image itself. Missing
or refused images are explicit failures, never Python execution. The
native-only endpoint facade retains only cold identity/capability values
and refuses Python model/provider/endpoint hook modules, SDK/frame ports,
credential resolution and codec calls.

The common-strategy image currently owns S/T + explicit chase-tail and
hybrid anchor selection. Shape codecs retain bounded candidate coordinates,
wire sites, digests and ownership evidence, and call the erased policy
with typed facts. Both contiguous and frozen projection paths and native
compact use this operation. An image-only replacement test selects a
different set of markers while the previous generation still holds an
open stream. The final binding also owns model-specific cache lifetime, counting,
compact, window/pricing, retry and recovery policies through typed receipts;
see the cutover inventory for production-path parity evidence.

ABI 49 also supports a model-image-owned response hook. The model
assembler binds an immutable read Lease to its factory; each generation
creates a uniquely owned request-local filter. The generic HTTP backend
feeds typed observations and drains their ordered receipts before physical
join, with no provider identity switch. A shape may invoke the model's
raw tool-input normalization capability before the shared typed call
contract. The ordinary Messages shape remains strict when no such
capability is bound. DeepSeek's separate assembly implements the DSML
grammar, lexical Markdown-aware streaming gate, native tool-input
normalization and terminal adaptation. Its model-owned hook cannot execute
a tool or install history. The built-in cold endpoint manifest selects the
image; arbitrary Python hook overrides are not silently substituted.
`ShapeHookBatchSafety` verifies the additional staged-receipt obligation
against the generated stream topology.

ABI 50 adds model-owned, cloneable replay review for private length
recovery fragments. Ordinary projections allocate no review object.
The first hidden fragment opens a Jacquard proof fold; each subsequent
fragment requires the exact endpoint, a matching typed semantic prefix
and an intervening continuation instruction. Frozen settled history cannot
authorize this exception. The shape parses raw parts, and the model image
reuses its own normalization for the proof. The proof is copied with
projection state, while the actual response hook reconstructs its private
continuation prefix only from active/detached R. Retained budget seeds
preserve the marker without granting replay authority. The closing fragment
carries the accepted replay and the provider source, permitting the portable
merge contract. Full native recovery orchestration remains migration debt.

ABI 51 moves the accepted-replay binding itself into the model image.
The raw shape decoder still validates the protocol, and the model hook
certifies the accepted replay before the terminal receipt leaves native.
Unchanged text/reasoning retains the original provider payload without
copying it. Transformed tool arguments and synthetic inventories produce
the exact portable effective payload and retain raw source evidence.
On subsequent history projection, the shape decodes effective and
original payloads separately; only the model's own normalization and
payload reconstruction may certify a non-identical semantic projection.
Merged recovery sources are reconstructed attempt-by-attempt and checked
against both effective wire and accepted parts. Diagnostic source cannot
grant tool authority. Certified terminal pins bypass Python replay repair.

Model ABI 16 carries an immutable tool-surface pin in the prompt request.
The execution-owned surface, budget boundary and prepared provider request
can share one ordered set of definitions. Inline IR seals its definitions
at decode. The registry checks the model ABI before binding a shape. Pair every shape image with the matching host and prompt IR library.

`ServiceAdapter<Backend>` projects the schema inside the image. Portal
captures the typed input, checks the callable signature and delivers the
typed result to FF's invocation awaitable. `lane::Invocation<R>` supplies
the erased operation for this one FF lane. Its only completion capability
is a physical result. Cancellation uses the contract's cancel method. All
submission and delivery must run on the owner lane, even for an operation
that starts IO elsewhere.

Submission owns the request through inline completion. On return it hands
an outstanding request to the delivery slot. The slot takes its receiver
before calling user code, so a reentrant completion or a retained duplicate
cannot repeat delivery or keep the finished request alive. A rejected
submission delivers the original Portal error. A backend that both finishes
and refuses has violated the submission contract.

`BoundInvocation<R>` adds generation admission and lifetime. FF reuses one
blueprint per result type and its built-in inline executor. The converter
lives in the shape image. Native IO uses `IoPort<HttpIo>`, `IoPort<WebSocketIo>`
and the corresponding storage and secret interfaces. The registry checks
module ABI 109 before calling any factory. The invocation receipt crosses
the image boundary. ABI 109 stores the outstanding operation directly in
its single owner slot. ABI 108 used an additional optional wrapper. Mixing
those layouts can corrupt the callback during completion. Rebuild the shapes,
assemblies, common strategies and host (SONAME 177) together and use a
separate build directory for any tests running against the prior images.

`Registry` loads an explicitly supplied, trusted prebuilt image with its
versioned C factory/destroy descriptor. The host and image require matching
C++ ABI, Portal/IR headers and compiler/STL. It validates shape identity and
ABI before publication. An old generation no longer admits Generate/Compact/
Count, including a prepared invocation started after retirement, but can
finish and close its existing streams. A bound handle or outstanding Portal
invocation pins its generation. Collection is an explicit owner-loop command
boundary, never an inline callback; the generation also reports quiescence.
Retirement and the shared lifetime pin are separate checks. `shutdown()`
closes all new admission and returns false while retirement remains pending.
Join old streams
and callbacks before destroying the registry and its borrowed IO pool; a
misordered registry destruction must not unload executable code that remains
borrowed. The registry map and each generation's lifecycle/callback count
have separate stable OwnerCells. A foreign thread is refused before Lease
access. Dynamic create, quiescence, destroy and dlclose execute outside all
registry Lease scopes. Detached generation pins are revalidated at collection;
the shared lifetime pin is intentional, since handles and outstanding Portal
invocations genuinely outlive a map entry. Publication moves prepared nodes
or the retired generation only after the candidate has been validated.
There are typed outcomes for invalid path/identity, loader or descriptor
failure, ABI mismatch, bind refusal, wrong owner, closed, capacity and
missing identity. A failed candidate never changes the active mapping.

Registry and generation lifecycles come from the Jacquard
`registry_phase.inc` and `generation_phase.inc` specifications. The generated
models plus guarded `ModelRegistrySafety` and `ModelRegistryReplacement`
check active admission, atomic replacement, exact binding, and reclamation
after handles/prepared calls/callbacks/streams join. The checker verifies
nine targeted mutant counterexamples:

```sh
python scripts/native/spec/check_model_registry.py \
  --jacquard <pinned-jacquard> --jar <approved-tla2tools.jar> \
  --output <private-verification-dir>
ctest --test-dir <native-build> -R native_model_registry_noexcept_test
```

The dedicated no-exception registry driver/test image and the complete four
shape images with the standalone and packaged model host compile
consistently with `-fno-exceptions`, `JSON_NOEXCEPTION` and strict Portal
closure checks. A regular exception-enabled ABI build remains an explicit
developer comparison option. A mode bit in the module ABI rejects mixed
JSON/Portal exception policies before binding the image. No dynamic compilation of user
text, automatic module discovery, untrusted code loading or live endpoint
activation occurs.

## Current verified scope

All four shape images implement bounded **text, ordinary function calls,
tool-result history and reasoning** in JSON and SSE: OpenAI Completion,
Anthropic Messages, OpenAI Responses and Gemini Interactions. Request-owned
semantic drafts append the closed IR parts in order. The converter owns raw
argument fragments, native item/step identities, signatures/encrypted replay
fields, and the provider's finish rule. A typed call is assembled only when
its arguments form a complete JSON object, with a stable id/name; malformed
arguments fail explicitly rather than becoming an executable placeholder.
The shape's ordinary thinking policy and tool definition/result projection
are included, not arbitrary endpoint/model-specific policies.

One wire event may produce more than one semantic observation. A small
batch carries the first observation without allocating a tail; the backend
retains the remaining ordered observations in the request's existing slot.
A ToolDelta contains a typed call preview, never an execution grant.
ItemCommitted records provider evidence (and the matching call id for a tool
item), not accepted L1 authority. Explicit cancellation withdraws undelivered
observations and the staged terminal. The existing lower physical join
receipt is still necessary before completion; no new scheduler or second
Portal operation state exists. ABI 4 added the call identity on the item
receipt and the redacted-reasoning delta flag. ABI 7 transfers an
owning HTTP `ReceiverPin` rather than retaining an escaping receiver
reference; ABI 8 also makes generation IO ports owning values. Rebuild
older images before publication.

Native replay keeps its original wire values, including raw OpenAI argument
strings, Anthropic signatures/redacted blocks, encrypted Responses reasoning
and Gemini thought signatures. The outbound replay must match the supplied
assistant's typed parts, with the same endpoint/model/shape lineage; reasoning
without native replay is refused, never synthesized. The pilot does not
assert cryptographic provenance of provider-opaque fields; actual accepted
replay authority remains with L1. Completion length/filter can retain
unaccepted call fragments in source_payload without granting tool authority;
that source-bearing replay is not admitted by the current candidate. Other
contradictory tool/failed or truncated terminal combinations fail closed.
Terminal-only JSON frames produce a sealed result, not synthetic previews.

Completion supports clean EOF after a known finish; Messages requires a
valid message_stop following closed blocks and finish evidence. Responses
and Interactions require a semantic terminal and matching item/step content
and identity, including arguments and reasoning evidence. All four shapes
preserve explicit empty length receipts without inventing text. An incomplete
Responses function item, or the last non-stream Messages tool block without
a closure proof on max_tokens, is retained as source evidence only and
never receives tool authority. A provider failure
carried inside successful HTTP status is distinct from a schema/protocol
failure. These intentionally bounded policies do not imply support for
arbitrary compatibility-provider extensions or malformed-argument recovery.

Responses, Messages, and Interactions implement native Count for supported
text, tool definition/result and tool-call histories. A trusted endpoint
binding explicitly enables count_input after its capability policy selects
the provider counter. Configuration is validated and compiled to a typed
policy once at binding time. Invalid options refuse publication; missing or
disabled capability refuses Count. Completion has no native Count.
Interactions projects thought summaries to model parts with `thought=true`.
The first part carries the step signature. A signature without a summary
gets its own thought part. Unrepresentable fields such as interaction-only
step identities still cause a refusal. This projection does not establish
exact token parity between Interactions and GenerateContent.
Count has a whole-request timeout and joins the lower HTTP
terminal; production turn cancellation/auxiliary binding remains a separate
gate.

Compact, multimodal/artifact parts, subscription-specific and server-side
continuation policies, model-specific hooks, transformed reasoning windows,
request-scoped instruction/cache policies, and their complete recovery
semantics remain explicit migration gates. None silently falls back or
becomes a weaker request. The new production host is selectable via `PAL_NATIVE_MODEL_SERVICE_PILOT=1`.
It admits basic HTTP/API-key generation through the dynamic shape images,
with explicit rejection of unsupported access, cache markers, metadata and
model hooks; it does not retry through another backend. The compatibility
compiler provides an exact semantic JSON wire proof before the native
converter stages a request. Native service mounting and production L/R
history authority remain separate; existing Python request projection and
auxiliary policies continue to own those production behaviors.

### Live owner and stream paths

A dedicated FF/libuv owner lane contains the registry, stable Lease cells for
mount stamps, an HTTP pool directory and exact stream handles. Each generation
pins its pools. The lane reaps unused pools between commands. A final
drain explicitly closes even idle pools before joining libuv, including
when the caller has abandoned its last stream. The runtime
compatibility admission fence checks endpoint identity before passing a value
into the lane. Mount plus generation selection is one command; subsequent
endpoint replacements cannot change a prepared stream's credentials,
converter or pool. The generation and pool are pinned by owning values.
Host ABI 9 also accepts immutable configuration pins. The Python endpoint
compiler seals the exact configuration once per bound lineage, credential
value and replay-binding policy; a request transmits the pin, not a
reconstructed tuple of strings, headers and options JSON. Credentials
are resolved at each admission. Explicit refresh clears the bounded plan
index, and retire/retain/shutdown release its entries. The shape path is
resolved on configuration preparation, not each warm admission; its
native generation image remains subject to the existing publication and
retirement rules. The FF owner compares pin identity first and otherwise
exact configuration values. Equal configurations reuse the active
generation; changed configurations validate before publication. A pin
confers no publication, stream or submission authority by itself. Shape
module ABI is unchanged, and the raw tuple input remains supported for
older resident images.
No native Lease is held during an external IO callback, dlopen/dlclose, or
Portal completion. The host submits only on first pull, after the caller can
bind the cancellation capability. A prepared cancellation consumes the
request without writing bytes; a semantic terminal waits until the lower
physical receipt. Retired generations are collected on later FF commands,
outside image callback stacks. The Jacquard host and shape stream phases and
guarded TLC models exercise these paths, including mutants for premature
release, stale credentials and unauthorized submission.

The selected production generation stream now uses one persistent
pollable descriptor and FF SPSC receipt channel per active stream. Pull
mode is fixed at Generate; a synchronous pull cannot consume a poll-owned
stream. The consumer's stable Lease slot reserves its single credit before
FF submission, rolls it back only on dispatch refusal, and returns a typed
observation after the matching readiness notice and ticket. Wrong owner,
wrong ticket, concurrent pull and close with a pending receipt are refused.
The host's generated Pulling phase fences close while a lower callback is
outstanding; final drain cancels that callback, resumes on a later FF
command, and collects images only after the callback stack has returned.
A lost poll consumer is explicitly abandoned after producer join, not
reported as a successful take.

The native generation program runs directly on the owner asyncio loop.
A short compatibility program awaits the native descriptor; it does not
start a Python iterator worker, call back into Python from C++, or queue
unbounded observations. Repeated task cancellation and wall timeout join
the exact active receipt before release. HTTP rejection evidence is
distinct from positive generation submission, so ordinary 503 retry
semantics remain intact. Auxiliary count/compaction and the existing
Python request compiler remain separate migration gates. The package
includes all four trusted prebuilt shape modules beside the resident
extension.

## Native L/R wire projection

A bound shape can now receive a core-sealed immutable effective L chain and
current R batch. It compiles only a previously unseen L root or the new
descendant segments, storing resident-sealed wire chunks in an owner-local
derived cache. The cache key is actual immutable object identity and
ancestry within a bound shape generation, not an untrusted revision string.
Each L segment is read through scoped Lease read access. A replacement or
rebind cold-builds the new projection instead of reusing stale bytes.

The same projector serves cold and split requests. Independent items,
Anthropic system blocks and Gemini system-instruction string contents become
append-only chunks. For merging shapes, an open item's already encoded
content blocks remain frozen; only R and delimiters are added. Completion
system trailing whitespace is a distinct frozen ref, removable when the
codec's same-role merge trims it. The root shell, policy and tools remain
request-local. The result goes directly to the generic HTTP chunk upload
cursor. The current implementation copies a small manifest of chunk refs
per request, not their bytes, and still sends full wire content over HTTP.
It does not implement provider-native continuation or cache-marker
injection. Split Count is explicitly refused until its full-input
projection is implemented, never performed on R alone.

The live host exposes exact native L tokens under an owner-local Lease
table keyed by endpoint and logical scope. Replace, append and forget
are generated Jacquard transitions; each update verifies the exact base
token, closed stable content, unique IDs and cross-boundary disjointness.
A request pins the exact owning L value, never resolves a later replacement
by count or scope alone. The append merges only new identity nodes.

`PAL_NATIVE_MODEL_PROJECTION_PILOT=1` enables the production split,
retaining the temporary full semantic-wire compatibility proof.
`PAL_NATIVE_MODEL_DIRECT_PILOT=1` enables the narrower no-wire-controls
cache dialect and basic model-policy route; it does not call Python wire
encode or decode and does not copy the chunk manifest for a proof. Cache
diagnostics explicitly mark unavailable Python wire descriptions and prefix
estimates, while actual native response/usage and submission receipts
remain authoritative. Real Pal runtime JSON and SSE tests prohibit Python
codec methods and synchronous native pulls, and compare the sent JSON to
the independent legacy codec. The native L1 source path now projects a closed eligible record once by
its exact table/record token, retaining an owning immutable native
MessageBatch. Portal transfers an owning typed batch handle (CPython capsule
as ABI boundary, no retained raw table alias). The native recipe compares
actual batch identities: unchanged recipes reuse the L token, a proven
prefix appends only new fragments, and a changed same-length recipe cold
replaces. A later table replacement cannot modify a pinned prior batch.
Host ABI 11 accepts the table owner's immutable settled batch-series pin
with separately owned leading raw/wire batches. The native L recipe
checks exact series identity and leading seals on the warm path, and
checks exact constituent ancestry when the selection changes. The budget
owner retains an aggregate segment of immutable per-batch facts for each
exact series recipe, without owning the history payload. Warm budget
preparation reuses that aggregate rather than iterating stable batches.
The aggregate preserves fingerprint order, scoped-instruction measurement
and the original replay guard error precedence; changed selections reuse
unchanged individual facts and construct a new aggregate. No model shape
ABI changes; legacy batch tuples remain supported.
Host ABI 12 adds a detached immutable replay-policy pin. The facade's
bounded endpoint cache selects it using a validated configuration snapshot
and exact registry replay bindings; a changed snapshot or binding list
requires a new pin. Both budget admission and owned Compact successor
checks carry the same native route facts and their own explicit route/payload
check modes. The FF budget owner checks the pin's endpoint before preparing
the request, checks effort before route before payload, and does not
reconstruct the policy from JSON on the typed path. The original projection
and the post-hook projection still receive their independent guard modes.
The legacy JSON guard remains an explicit compatibility input; the native
shape and IR ABIs are unchanged.
Host ABI 13 adds the typed budget request surface for requests with a
retained effective-policy pin, frozen (or empty) tools, and only admitted
facade-local metadata. It passes the exact native L/R and tool owners
without manufacturing a replacement Python request or serializing its
local accounting/prompt metadata. With an owner-pinned preamble, the only
content JSON input is a newly authored suffix array, with the existing
exact Compact slot contract. The budget
owner seals the full typed request, reuses an immutable empty suffix, and
skips empty fact-segment construction. Retained Count/Generate use the same
measured request. Inline tools, unported extension metadata, unpinned
policy and older images keep the explicit legacy envelope.
Host ABI 14 also accepts a typed usage profile: the live cache generation
and the exact endpoint configuration digest. The budget owner derives the
tool choice, thinking level and manual budget partition from the actual
sealed request and retains those facts with a measured usage prefix.
Settlement uses the live profile identity but the immutable measured
policy; it cannot pick up another in-flight operation's setting. The
existing scope, tools, reasoning-context and fingerprint checks remain.
The facade retains the static digest only for a validated immutable
endpoint snapshot and exact current adapter/replay registry facts; the
legacy digest spelling is preserved (including numeric JSON types).
Mutable endpoint rows are recomputed rather than trusted as reusable
configuration. Legacy opaque boundary strings remain a distinct input.

The actual two-turn JSON/SSE runtime tests prohibit serialization of settled
history through Python and still match the independent Python codec.
Core's recipe is tied to the exact effective message tuple and revoked if
a model hook changes it. Unsupported source transformations (artifacts,
continuity, noncanonical metadata) explicitly use the compatibility-effective
source adapter, still on the same native converter and no hidden provider
fallback; attempt diagnostics identify native_table versus
compatibility_effective. Python full-history selection, budget and
remaining visibility/mutation policy still need migration.

The current one-entry-per-binding wire cache is discarded on rebind. A replacement
is published only after complete successful preparation, including R and root
assembly. Storage refusal reports unavailable/not_submitted without altering
the previous cache. Old in-flight uploads pin their own immutable bytes
independently of the derived cache.

## Typed parse rejection (ABI 6)

All four shape modules consume the core IR's result-returning parser.
A malformed SSE item or successful HTTP body settles explicit protocol
failure with the original IR error category and safe diagnostic; a malformed
HTTP rejection body retains the provider failure and HTTP status instead of
pretending the detail was successfully decoded. The same rule applies to
Count. ABI 6 also covers result-returning core value operations.
All nested argument, replay, encoding and response-seal operations now
propagate typed results directly; the legacy exception adapter has been
removed.

## Private build

```sh
cmake -S src -B build/native-model \
  -DPAL_NATIVE_BUILD_APP=OFF -DPAL_NATIVE_BUILD_TESTS=ON \
  -DPAL_NATIVE_BUILD_IR=ON -DPAL_NATIVE_BUILD_HTTP=ON \
  -DPAL_NATIVE_FF_INCLUDE_DIR=<ff> \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<jacquard-include> \
  -DPAL_NATIVE_PORTAL_INCLUDE_DIR=<portal> \
  -DPAL_NATIVE_LEASE_INCLUDE_DIR=<lease> \
  -Dnlohmann_json_DIR=<json-cmake-package>
cmake --build build/native-model --target native_ir_driver \
  native_model_service_driver native_model_count_driver native_model_tool_driver \
  native_ir_noexcept_driver native_model_projection_driver pal_model_openai_completion \
  pal_model_anthropic_messages pal_model_openai_response \
  pal_model_gemini_interactions -j1
PAL_NATIVE_IR_DRIVER="$PWD/build/native-model/native_ir_driver" \
PAL_NATIVE_MODEL_BUILD="$PWD/build/native-model" \
python -m pytest -q tests/isolated_demo/developer/test_native_prompt_ir.py \
  tests/isolated_demo/developer/test_native_model_service.py \
  tests/isolated_demo/developer/test_native_item_model_service.py \
  tests/isolated_demo/developer/test_native_model_count.py \
  tests/isolated_demo/developer/test_native_tool_model_service.py \
  tests/isolated_demo/developer/test_native_lr_projection.py
```

Optional local preparation benchmark (run from the checkout with the test
interpreter): `python -m scripts.native.model.benchmark_projection
build/native-model --pairs 5`. The driver measures Generate admission,
not provider response latency, and checks byte equality.

The isolated FF/libuv driver uses the actual generic HTTP port and loaded
`.so` images. The resident opt-in model lane and packaged images described
above are tested separately from that driver. Full converter/model policy
parity remains a migration gate; the pilots retain an explicit rollback path.

### Typed shape admission and settlement

Common request/segment admission and Count decoding now return typed
`Failure` results. Count's `JsonExchangePhase` governs head, body rejection,
physical join and unresolved lower ownership. An invalid response is not
reported as joined until the exact lower receiver has settled; an unresolved
admission keeps its lower ownership evidence.

All four converters now use the same immovable `SemanticDraftCore`, constructed
inside the stable stream owner slot on the model FF lane. The draft owns all
mutable semantic parts and identity; it never publishes a mutable reference.
Provider identity updates validate the whole candidate before committing,
and finish/commit/identity/settlement use the generated `SemanticDraftPhase`.
After valid finish, semantic writes are refused; on seal, only a core-owned
immutable response pin escapes. The special Gemini empty-length receipt uses
the same terminal rule and retains replay when present. Request-local
synchronous comparisons are non-escaping implementation borrows, not leases
transferred across threads or callbacks.

The real `native_shape_validation_noexcept_driver` is built with exceptions
disabled and covers typed malformed inputs, identity atomicity, semantic
transition guards, exact Count join and unresolved ownership. Generated
relations and guarded models `JsonExchangeSafety` and `SemanticDraftSafety`
are checked by TLC along with negative mutants. The shared usage accumulator, argument parsing, counter reads and observation
batch assembly now also use typed outcomes. The actual Completion and
Anthropic response/stream decoders are compiled in the exception-disabled
test target as well as the packaged images. Anthropic nested content blocks
use the generated `AnthropicBlockPhase`; exact index, matching delta type,
finish-before-open and signed-reasoning commitment are separately checked
guard obligations. No nested block reference escapes its owner step.

The Responses decoder also uses typed outcomes and the generated
`ResponsesItemPhase` for item admission, nested block text completion,
argument completion, close and terminal settlement. Exact indices, validated
final content and terminal evidence are separately modeled and tested.
Gemini's generated `InteractionStepPhase` similarly guards start, exact
step index, delta kind, commitment and terminal evidence. Its signature
must remain unchanged once present; empty-length settlement preserves its
explicit meaning. All four actual decoder bodies now compile and execute
together with exceptions disabled, and the shape receive callback returns
typed failures rather than translating decoder exceptions. The unused
throwing semantic, observation, usage and item helpers have been removed.

### Complete typed shape image build

The common Generate/Count encoder, frozen projection and wire writer now
return typed failures. UTF-8 (including object keys), non-finite numbers,
non-JSON values and excessive nesting are refused before serialization.
A wire storage refusal discards the uncommitted candidate without replacing
the last valid cached projection. Frozen-left read authority is held only
long enough to take an immutable batch pin; serialization occurs outside
that lease. Splices transfer owning chunk pins from the request-local
candidate rather than returning spans into the cache.

Set `-DPAL_NATIVE_MODEL_NOEXCEPT=ON` along with the normal IR/HTTP
dependencies to build the actual shape images, registry, IR and native model
host consistently without C++ exceptions and with strict Portal checks.
This mode also works with `PAL_NATIVE_BUILD_LIVE=ON` and is selected by the
payload-enabled native wheel build. The Python bridge sees only the typed
owning DTO port in `libpal_native_model_host`; native FF and Portal invocation
definitions are isolated in that library and its images. The shared IR JSON
mode is uniform. Legacy Python HTTP/WS JSON-envelope conversion is confined
to a separate exception-enabled namespace and never supplies model IR.
`MODEL_NOEXCEPT_ENABLED` declares the actual mode; the model loader rejects
images with the incompatible ABI bit before binding. The lower HTTP/WS
and resident reducer also compile without exceptions.
`-DPAL_NATIVE_LEASE_CHECKING=ON` verifies Lease access at runtime even in
Release. CPython conversion exceptions and system-wide STL allocation
exhaustion remain explicit boundary/audit obligations; no claim of
recoverable allocation at every dependency is made.

### Provider-independent token arithmetic

`budget_values.hpp` now implements the existing Python local estimator on
typed IR, including exact default-spaced UTF-8 JSON byte length, shortest
float display, scoped-instruction exclusion, opaque native token bounds,
image overhead, and tool schema/description accounting. It measures JSON
without materializing a wire string. The dedicated exception-disabled
driver is tested against Python (including 20,000 deterministic floating
point/Unicode JSON values). The FF-owned `budget::Book` now caches the immutable per-batch facts and
exact usage boundaries; native recipe batches are shared only as immutable
facts that may outlive a replaced recipe. Exact pin identity admits reuse,
never batch length alone. Prefix comparison skips identical fact segments
and compares semantic fingerprints only where identity changed. The
existing Python usage-boundary equality and scoped-instruction delta
accounting are retained, including empty growth.

The opt-in direct model runtime measures the existing exact history recipe
without serializing settled messages, publishes usage boundaries to this
owner, and does not call the Python estimator or fingerprint scanner on
that route. Actual two-turn JSON/SSE parity checks both the provider wire
and the native estimate against independent Python references. The bound
`BudgetBookSafety` model and negative mutants check exact facts, reuse,
prefix, baseline and refusal guards (the advisory cache itself is
candidate/commit value transformation rather than a lifecycle phase
machine). Model-specific provider-count/compact routing and the Python
history selection remains a migration gate. The same immutable batch-pin
facts now carry distinct opaque replay-route evidence, native-window
origin/schema, effort lineage and structural/accepted-tool-inventory
validation. The direct request compiler uses this native guard before
provider Count or generation, with an explicit bound policy and separate
checks for the original and hook-transformed message tuple. Guard refusals
do not commit a new recipe. Stable batch content is not scanned again on
a cache hit; no borrowed payload crosses the FF owner. Other runtime
handoff checks and unadmitted provider features remain migration gates.

### Native auxiliary shape operations

Count accepts an explicit full-projection contract instead of counting only R.
Responses and Anthropic reuse the existing sealed generation input chunks
while changing only their Count root schema; Gemini's different API
reprojects the complete native batch chain, not a Python-owned L.
Successful joined Count evidence is cached by exact native wire bytes within
one bound converter generation; replacement cannot inherit a cached result.
Read-only compact evidence may use the cached source chunks. Examining a
different successor keeps the source entry available for the following
compact submission.
The existing JSON exchange phase owns physical join for both operations.

Responses now also implements the standalone model/input-only compact
request behind an explicit model option, including compact-source Count.
Its typed proposal carries validated opaque output and provider usage, not
history installation authority. The common module ABI base is now 12
(with the existing exception-mode bit). Actual loopback tests compare
full and split payloads with Python, verify Count cache reuse and reject
malformed or provider-failed compact responses. The common `prepare_aux` Portal method stages uncached Count/Compact in
the very same generated stream lifecycle and FF one-credit observation
channel as Generate. Count/Compact terminal types are distinct, and
`AuxStreamSafety` checks operation identity and physical join. A cache hit
returns a typed Counted receipt without creating a lower stream. Cancel,
Close and abandonment use the existing owning stream pin.

The direct runtime Count preflight now executes on the existing FF
effect program, not a Python worker or Python wire encoder. Synchronous
callers use the same program without poll effects. Auxiliary cancellation
shares the parent's cancellation gate but not generation submission
evidence. Tests drive actual Count→Generate, cached Count, pre-submission
cancel and repeated post-submission cancel on a local provider, including
an exception-disabled shape build.

When budget policy requests a provider generation Count, the model host
retains the decoded inline R and the immutable price terms together.
`MODEL_COUNT_INPUT_ENABLED` advertises the additive host entry points.
The facade passes the request identity, the published L access and any
active or detached history handles. For an unscoped history recipe it
supplies the settled handles in order and the authored preamble if needed.
The owner strips history-local metadata, validates the wire suffix and
reuses the sealed message batch when its contents already match. Joining
separate batches or filtering fields can still allocate a native batch.
A standalone preflight releases R once its local decision is complete.
Standalone Count and older images use their existing request contract.

With `MODEL_GENERATE_INPUT_ENABLED`, generation planning returns a handle to
the decoded R even when the budget decision is local or the request has no
scope. The facade binds the handle to the effective request and endpoint.
Each attempt on that request opens its own stream on the model lane using
the current mount, L token and ordered wire projection. Count can share the
same decoded R while retaining its own price terms. When length recovery
changes the request, the replacement takes a fresh opening. JSON and SSE
use the same input contract.

On a scoped generation, `MODEL_USAGE_PREFIX_ENABLED` lets the budget owner
return the exact measured message fingerprints, tool definitions, reasoning
context and instructions in an immutable handle. The prepared request owns
this handle through retry and completion. Accepted usage adds the terminal
message to those facts and publishes the token count under the cache profile
selected at completion. A later measurement on the same scope can proceed
while an earlier response is in flight. Standalone preflight does not retain
a usage prefix.

With `MODEL_AUX_INPUT_ENABLED` the compact program keeps a measured input
for its source, pending request and successor. The source handle supplies
the decoded R for exact source Count, preamble and effort evidence, and the
Compact submission. Pending and successor requests each use their own handle.
The price-tier probe uses the same admission path. Each operation takes its
current mount and L access. A cache hit returns a count immediately, an
evidence query returns its value, and an HTTP operation owns a separate
stream. The history owner retains installation authority.

The direct Responses compact program uses these FF receipts for
exact compact-source Count, Compact and successor Count. A pure
`describe_compact` prepare returns typed logical-preamble/effective-effort
evidence without reserving or opening a stream. The Python history owner
still authorizes the window and manages its next-request/tier/adapter
guards; it does not call the Python wire encoder or an SDK worker. Opaque
output is appended unchanged, not interpreted as executable history.
Covered logical preamble items are independently sealed chunks: a matching
window can drop a suffix from its local manifest without mutating the
shared L or serializing unchanged system bytes. Generation and compact
source have separate derived caches; configuration updates omitted for
compact still count as adjacency barriers. Attempt usage and safe
transformation diagnostics remain visible. Explicit cache controls remain
an admission gate; refused preparation does not spend a premium attempt.
The loopback comparison covers the complete compatibility program with
dated preamble retirement, effort pin, opaque historical calls, usage and
transformation evidence. Remaining handoff/owner policy and unsupported
shape features still require native conformance work.

### Default shape admission

Normal native composition instantiates the declared model host and selects
the direct route before native generation preparation. It checks the bound
endpoint access, provider/model hook, and no-wire-controls policy, then the
request's admitted semantic features. Table-owned stable history carries
detached token-bound image, native-window, unbound reasoning, effort and
replay-binding facts; only preamble and R (or explicit compatibility IR)
need their payload inspected by route admission. Stale registry policies are
refused, not re-sent through a blocking worker on the owner loop.

This is capability negotiation, not fallback from a failed native operation.
The explicit pilots do not negotiate and maintain their strict failure
contracts. Real two-turn default runtime tests distinguish a plain native
shape (no Python encode and both requests use FF poll/L tokens) from a
provider-hook policy selected for the compatibility codec before submission.
Provider extensions such as DeepSeek normalization, OAuth continuation and
explicit cache wire policy are still separately owned compatibility
strategies, not a claim that every installed endpoint already uses native
shape decoding.

Accepted replay bindings and rename evidence belong to the bound endpoint
configuration. Raw source_payload is diagnostic only; accepted payload
semantics (including ordered merged Completion messages) are checked before
send. Generation replacement revokes removed alias authority even when a
prior immutable L token is retained.

## Responses: compiled scalar event envelope pilot

Responses is the first shape to consume the common `JsonTokenSink` grammar
rather than materializing an SSE event into an ordered JSON DOM. The
provider-neutral scalar scanner lives in the common IR library. It emits
owning string values, numeric and structural tokens to one synchronous sink.
`responses_event_parser.hpp` compiles two finite-name DFAs with TMP:
decoded field keys and accepted event names. The event declarations also
generate the required-field masks and result-kind dispatch. Compile-time
checks disallow duplicate/empty names and mismatched kind-table positions.

A valid event contains typed indices, sequence evidence, strings and its
declared payload. Wrong types, missing required fields, duplicate keys,
invalid JSON/UTF-8, excessive depth/nodes and out-of-range counters return
typed protocol errors before the semantic reducer sees the event. Field order
is immaterial. Existing top-level extension metadata is still allowed; its
tokens are checked for syntax, limits and duplicate keys but not turned into
a DOM. The explicitly retained `response`, `item` and `part` subtrees keep
their original ordered replay JSON and existing semantic validators. The
legacy bare terminal and provider-error detail use an explicit cold whole-
object decode, not a fallback when the compiled parser refuses input.
Non-streaming response bodies, tool arguments, request serialization and
other shape grammars retain their existing implementation in this pilot.

The Responses item/semantic lifecycle remains the existing Jacquard relation;
the TMP DFA is a finite lexical name matcher generated from its declarative
language, not a parallel business-state machine. The SSE layer still supplies
a complete event; the scanner does not retain input references across FF
suspension. The next SIMD scanner can emit the same tokens to the same sink,
without changing the shape or its lifecycle. This version has no SIMD claim.

Use the exception-disabled shape validation driver for the malformed, valid,
Unicode/escaped-key, depth and duplicate-key tests. Compare the scalar
envelope with DOM parsing on three common delta shapes using:

```sh
cmake --build build/native-http-live-noexcept --target native_shape_validation_noexcept_driver pal_model_openai_response
build/native-http-live-noexcept/native_shape_validation_noexcept_driver --benchmark-responses-parser
```

The common IR token entrypoint is additive to the native shared-library ABI:
a new Responses image requires the rebuilt IR library. An older incompatible
library fails image loading explicitly; no alternate parser is selected.


### Batched SIMD scanner selection

The compiled Responses envelope now selects the new shared IR scanner's
automatic mode. Its scalar, AVX2 and AVX-512BW classifiers feed exactly the
same shape sink and lifecycle. Each 64-byte batch is compressed into masks,
including a bounded tail; accepted token values, required fields and typed
refusals remain unchanged. The reference scanner remains explicitly
selectable for tests. The shared canonical parser now uses the same scanner
for Completion, Anthropic, Gemini, non-streaming bodies and retained replay
JSON. Their DOM sinks and semantic contracts remain unchanged; only Responses
has the compiled event-envelope sink at this point. No provider-specific
SIMD or HTTP business rule has been added to the resident.

### Native-selected L and the compatibility edge

On admitted native-direct requests the history owner now issues the settled
projection before prompt assembly. The request carries its exact preamble,
native batch pins and Python-authored R. The model host uses the existing
direct left recipe and independent R encoding rather than making a Python
copy of L as proof. Budget, cache-anchor and submission identity queries
consume detached facts/identities, while an actual compatibility reader can
request the exact projected history on demand. Provider-specific transforms,
continuity and artifact policies still select their explicit compatibility
path. This is not a claim that all Python request orchestration has moved.

### Typed active-R input

The host Portal request and budget DTOs now optionally carry an exact
native active `MessageBatch` pin in addition to the external request
envelope. Older tuple forms remain explicit compatibility inputs. The
envelope's messages are only the externally authored suffix when the
pin is present, never another copy of the native active messages.
The host's native decoder reuses the original batch directly when the
suffix is empty, or reserves one combined native vector otherwise.
The FF-owned budget book appends the active facts as a separate segment
and reuses them only while the exact pin remains current for that key.
No model shape ABI or lifecycle topology changes. The host library and
Portal binding are rebuilt together as one native wheel.

The Python request view exposes a lazy active compatibility reader.
Direct route admission consumes detached active facts; explicit legacy
codecs, hooks and diagnostics may materialize it on demand. The ordinary
default two-turn SSE test asserts that both budget and generation take
the native R pin and perform no active projection materialization.

### Native joined assistant preview and response pins

The host-only receipt wraps the existing shape observation without changing
the independently loaded shape ABI. A joined semantic observation seals its
typed delta and appends a shared immutable balanced preview prefix on the
FF owner. Count/finish facts and the current delta support a cold observable
parts reader without accumulating Python text snapshots. A terminal keeps
the core-owned response pin alongside the compatibility result; the exact
untransformed accepted response can enter L1 and the budget book without
another JSON encode/decode. The FD boundary permits only these specifically
verified detached IR capsule kinds, not generic capsules or borrowable
stream state. Host ABI 10 adds the exact committed-item count to the
joined preview receipt and binds a tool commitment to the already-sealed
call on the owner lane. The Python facade no longer reconstructs the
commit index or revalidates duplicate call semantics on this path. The
observable metadata mapping reads the immutable preview prefix only when
an explicit consumer asks for its commit list; text/reasoning previews
do not rebuild it. A zero count needs no read. In-progress metadata and
parts must refer to the same exact receipt; authored replacement outside
that boundary materializes the compatibility metadata instead.
The immutable preview tree and shape module ABI are unchanged. Old
explicit portable observations, older resident images and authored
transformations keep their compatibility paths.

Resident-only deferred presentation has a second Portal projection of the
same joined poll receipt. It calls the same FF take command, so full and
presentation takes cannot consume one ticket twice. The presentation
converter carries only the fragment, semantic kind and exact detached
preview facts; it does not emit a delta capsule or materialize linked
tool arguments, item metadata or a public response update. The runtime
retains the latest preview for failure and timeout evidence and creates
a compatibility partial response only on those cold paths. The joined
terminal, accepted L1 contribution, usage/replay facts and tool authority
use the original typed terminal path. Public generation and authored
or older-image routes retain the full update contract. After a resident
receives the first semantic receipt, further preview pulls use the
owning task directly when waiting-status polling is no longer needed.
No new poll authority or lifecycle transition is introduced.

### Compiled streaming envelopes for the remaining three shapes

The other three native images now have their own envelope header:
`completion_event_parser.hpp`, `anthropic_event_parser.hpp`, and
`gemini_event_parser.hpp`. Like Responses, they compile their finite
key/tag languages at build time using the common `wire_dfa.hpp`. The
shared SIMD/scalar JSON grammar emits tokens into shape-specialized
typed slots; neither the stream envelope nor ordinary delta objects
are materialized as general JSON objects. Completion also recognizes
its single-choice array and preserves absent/null/text distinctly.
An explicitly admitted open subtree (usage, replay material, tool call
arguments) still uses ordered JSON where the semantic contract needs its
exact provider representation. Unknown envelope fields are checked for
syntax, duplicate keys and limits even when ignored. The legacy delta
allowlists retain their actual admitted value domain, including the
difference between empty containers and string primitives. Completion
retains admitted null/empty-container extras in wire order.

Provider failure evidence (and the Interactions bare terminal) has an
explicit cold whole-object decode. A refusal in the typed parser does
not invoke the old generic path as a fallback. The shared scanner
is unchanged; the native images continue to own their provider codec,
strategy and lifecycle, and the HTTP layer remains provider-neutral.
Anthropic block and Interactions step transitions continue to use
their generated Jacquard relations; no business-state transition is
implemented by the lexical DFA.

The exception-disabled shape validation driver exercises all four
envelopes, cross-scanner equivalence, the old DOM extension predicates,
and accepted replay. The following isolated benchmark compares the
three new typed sinks to DOM extraction under the same automatic
scanner, with matching checksums:

```sh
build/native-http-live-noexcept/native_shape_validation_noexcept_driver --benchmark-three-shape-parsers
```

### Shape-certified native terminal replay

In model image ABI 13, `Completed` carries an explicit shape-owned
`ReplayProof`. The packaged shapes prove the semantic replay inventory
during settlement. Interactions also performs the prior native endpoint
normalization for absent/null function arguments with original source
evidence. The common host does not dispatch on shape identity.

A proved terminal carries a distinct `ResponseFacts` value (semantic
fields with replay omitted, plus locator) and the detached native
response pin. The Python mapping view of either accepted or source
replay invokes an explicit cold member read on that pin. That pin owns
immutable IR independently of the stream, generation and dynamic image.
No callback is stored in the detached Python view; it meets the existing
fd boundary's ordinary detached-value contract. The endpoint verifies
the receipt's selected shape/endpoint/model binding before accepting it
without replay materialization. Authored replacements lose proof;
unproven images use the complete compatibility receipt selected before
serialization. An invalid certified receipt fails rather than retrying
the complete path.

Rebuild all images and host together after the ABI change; old images
are rejected by dynamic registry admission. The ordinary runtime tests
track cold reads and assert zero replay materializations in native two-
turn generation, while direct shape tests read exact replay after host
shutdown and compare it with the reference. The full durable JSON
encoder remains unchanged.

### Terminal parts and accepted tool-call locators

The shape-certified terminal receipt additionally keeps its complete
semantic parts on the native response pin. Its typed summary includes
the part count, separate UTF-8 byte counts for answer and reasoning,
and ordered tool locators (call ID plus exact part position). Each explicit
text read checks the extent against its sealed member and caches the
result independently. A single nonempty segment decodes from its owner. The common host does not serialize
all semantic parts or arguments to the normal terminal Facade.
The explicit full-parts compatibility reader verifies its reconstructed
value against those facts. The single-call reader rejects a wrong
position or identity without searching other parts.

The native TurnExecutor uses the inventory and keeps the detached
call sequence through the existing generated turn program. It validates
the next accepted call before reading only that Facade's tool value;
channel presentation can explicitly read the same immutable call.
No replay or complete semantic parts read is needed in ordinary
native tool and answer rounds. The full durable encoder remains
the portable/reference path, not a fallback after a typed refusal.

Model image ABI 14 adds a detached, range-checked history input to the request
IR. All four shapes feed its slices through a single projection state before
appending the authored suffix. A shape can reuse its frozen wire projection
for the same immutable input and encoding policy. In ABI 15 a new detached input can
reuse wire chunks when its ordered batch identities, offsets, counts and
metadata selection match. Rebuild the resident host and shape images together.
The frozen input capsule uses v2 of its native type.
A cache entry owns the wire chunks and the shape-specific data needed to
append R. Its weak source identities let history release the original cut.
In-flight uploads hold their own immutable chunk handles. The generation anchor and a detached compact
prefix are mutually exclusive. Rebuild the host and its shape images together.

A Responses compact evidence query can prepare the same frozen wire prefix
as source counting and submission. The converter retains the latest declared
effort and any invalid effort observed before compact fields are filtered.
Evidence reads the leading system/developer messages for its covered prefix.
The full portable envelope remains available for standalone IR requests.

With a Responses Compact proposal, the resident validates the opaque output
and moves it into a detached immutable native value. Both synchronous and
polled callers receive this handle with separate usage and diagnostics.
Measured source and successor descriptions return detached logical preambles.
The history rule selects one of those handles and accepts retirement of a
trailing developer UTC date when the resulting preamble matches the successor.
The frozen successor and history installer both accept the selected preamble
and output handles alongside a small envelope. Each validates the envelope's
empty prefix slot and fills the native replay object before publication.
The final token count updates the marker while retaining both handles.
Explicit public reads produce cached immutable Python views that survive
endpoint retirement and model host shutdown.

When a Python-authored suffix contains a native compact result, its envelope
carries the message identity and position beside the output handle and optional
preamble handle. The FF model lane restores each replay into the decoded JSON
before the usual budget and request checks. Positions start at the inline
suffix even when the request has a separate native prefix. The model-host
library uses ABI version 2 for the owning slot values. Previous model images
receive ordinary public JSON through the capability-checked facade.

Each direct Responses compact invocation owns a Jacquard admission machine in
the resident model host. The source must fit strictly inside its physical
window. A pending estimate above target requires an exact count, and an exact
pending count at target leaves no room for the compact seed. The counted
successor may use the entire target. The machine records premium exposure at
submission or an uncertain submit failure. Python drives the effects and
assembles the replay envelope. Portable invokers and older resident images
keep their existing admission path.

The compact source price probe counts the shape's compact projection.
Each retained model input carries the standard price threshold from its
own budget measurement. The FF model lane compares the exact provider
count to that threshold on a joined stream or cache hit. Only the tier
crosses Portal. A different threshold can reuse the same exact wire count.
Model host ABI 3 covers the extended measured input and observation types.

The native policy compiler receives the endpoint's declared thinking-level
mask, output ceiling and supported reasoning/manual-budget capabilities as
typed rules. It resolves the lowest allowed level, frozen configured
selection, default reasoning context and output clamp, or returns a precise
refusal code. An unresolved configured selection requests the owner's
settings value before continuing. Python supplies the model hook result
and settings receipt, and presents the effective policy as the existing IR
view. The compiler is a pure value transformation without mutable state
or allocation. Validated endpoint snapshots freeze the capabilities and
reuse their identity fingerprint through transport composition and preparation.

The effective policy compiler also returns a detached native value containing
the five resolved settings. The public Python policy facade keeps an opaque
handle through an unchanged request. An authored replacement drops that
handle. The native request envelope carries only the two authored fields
(temperature and tool choice) beside the resolved value and the message
slots. The Portal frame copies the resolved value into the owning host
request or budget input. IR decoding rejects mixed full and retained policy
fields and still validates the entire sealed request. Public serialization
and older resident images use the full original policy. Model host ABI 4
covers the extended request and measurement inputs.

A native compact attempt is now owned by the same FF lane as model
streams. The retained measured input carries its physical and pricing
limits, estimate and target. The attempt binds the exact source seal,
reserves one count receipt at a time, and settles both cached and joined
source, pending and successor counts in the model lane. Pending inputs
that fit locally allocate no poll channel or wire projection. The
generated admission machine reaches Binding after checking the counted
successor. The caller supplies the current Python adapter identity
comparison before publication. Explicit finish removes the attempt on
success, refusal or cancellation. A late count for a retired attempt
cannot advance a new attempt, and its physical submission extent is
retained. The host ABI is version 5 for the extended prepared inputs and
compact count receipts. Older images retain their established scalar
admission path.

For ABI 6, owned compact source and pending description receipts are
settled on the attempt lane in their required order. Each matches its
exact retained request seal. The final description authorizes one
submission, and the submission opening takes the authorized target
directly from that attempt. A successful joined proposal advances the
attempt to successor verification inside the stream owner. The final
adapter receipt completes and retires the attempt in one command.
The facade's older scalar describe/submitted control actions are refused
by this image; prior ABI images retain their original controls. Python
still runs the model hooks and prepares the replay envelope, and still
supplies the endpoint adapter identity at publication.

For host ABI 7, the compact replay marker is a sealed native value as well.
The prefix comparison chooses an existing immutable evidence pin, and
the marker retains that pin together with the compact route, adapter and
effort facts. Binding the counted successor produces another immutable
marker sharing the same prefix. Native inline request slots and frozen
history insertion/install consume the output and marker pins with an
empty marker slot; a nonempty slot or mismatched route is refused.
Portable readers still see the exact legacy replay mapping, materialized
only when read. This change extends the host's slot layout, not the shape
image ABI. The attempt's evidence/body retention and successor preparation
still require consolidation on the model lane.

Host ABI 8 retains the description evidence on the admitted attempt. The
source and optional pending description seal the marker in the model lane;
only the ordered admission receipt leaves the lane. The joined Compact
proposal moves its opaque output into the attempt's native pin. A host-only
owned proposal observation carries the two pins and reporting metadata
without changing the normal observation storage extent. Before opening a
successor Count, the owner checks the projected continuity seed against
its own marker and output. Completion consumes that attempt's joined
successor count, rechecks the supplied adapter-binding fact, and returns
the bound marker while retiring the attempt. No caller-provided count or
marker can complete an owned replay. The previous standalone seal/bind
and scalar control operations remain explicit compatibility contracts.
The interpreter's Unicode decimal ranges are captured once at bootstrap;
the lane's prefix comparison is entirely native and has no Python call
or GIL dependency. Python still supplies the external adapter identity
and compiles the successor request; moving the unchanged prepared
projection into the owned successor Count is the next ownership boundary.

The additive owned-successor operation on ABI 8 uses the actual bound
projection retained by the completed Describe receipt. No pending input
means a new one-message request with the measured source's effective
policy, tools and request instructions. A pending input means an immutable
splice immediately after its logical system/developer preamble; existing
left segments and detached message slices are reused. The new splice
operation preserves the source's metadata selection. The native owner
measures that exact constructed value, applies the same constexpr FF
budget/pricing program and reserves its successor Count using a move-only
candidate. The unchanged buffer never passes through Python. A different
external cache or model policy, a user-authored hook, or a custom hook
implementation takes the explicit ordinary compiler before opening Count;
a refusal on the admitted native operation never retries through it.
Credential resolution and current route policy remain typed facade inputs.

### Active model projection ABI 17

The active native history handle is a distinct sealed `ActiveInput`
of message ranges. Its ordering is frozen L or detached leading input,
active R, then newly authored messages. The retained budget seeds pin
the exact active input. A shape's leading and active encoded states
are cached separately; an exact active-range extension reuses the
previous chunk manifest and encodes the appended ranges. Failure and
inspection leave the last successfully encoded state intact. The
model host and IR library sonames are 15 and 17 respectively; dynamic
images lacking this request contract are refused at registration.

### Request-local instruction image ABI 18

The endpoint mount supplies the boolean `instructions` authority for each
shape. A nonempty request instruction without authority refuses before
submission. The codec, not HTTP or the resident core, selects the
wire placement. Chat Completion retains separately sealed head/body
array lanes, Messages extends its system blocks, Interactions extends its
system string, and Responses writes its dedicated field. The instruction
is not stored in the derived L/R prefix cache. Warm instruction changes
and withdrawal preserve sealed chronological wire chunks. Both
contiguous and detached/active projections participate in the same shape
contract; provider-side token cache invalidation is not claimed absent.
The model host soname is 16 and IR soname remains 17.

### Generation strategy image ABI 19

The ordinary shape converters own non-off generation policy. Cold mount
options distinguish authored temperature support and explicit sampling
override from the exact-model default; the image applies the latter.
Messages owns always-adaptive effort and manual-budget validation, and
Interactions consumes its explicit store policy. These are payload
guards and pure codec policy, not new state transitions. ABI 19 rejects
pre-policy images and the host has soname 17.

### Presentation credit filters nonsemantic network activity

Private resident presentation admits a dedicated typed poll operation.
A single consumer credit can traverse any number of lower headless
Activity observations. The native host retains its exact generated
Pulling phase and lower generation pin over these observations, and
schedules the next lower pull through FF's non-inline admission.
The response head, semantic update or joined terminal completes the
credit exactly once; cancellation can interleave with every continuation.
An FF continuation refusal is a typed uncertain transport failure, not
a successful empty update. Raw/public polling retains its original
Activity contract. Host soname 19 adds the private poll entrypoint;
shape image ABI 20 is unchanged.

### Messages turn-scoped instruction capability

Image ABI 21 binds `turn_scoped_instructions` and `effort_updates` at the
endpoint plan. Messages owns `clear_at`, per-user effort updates, and the
corresponding beta headers. The generic HTTP backend has no knowledge of
these fields. L/R input is accepted only if the complete logical order has
a valid scoped-instruction predecessor; the immutable L tail supplies that
proof for the first R instruction. The scope-preserving history pin uses the
same typed IR as the ordinary projection; the transport never sees the
record's local reminder metadata.

### Automatic cache affinity

Image ABI 22 accepts the typed `cache_affinity` model option: kind `none`,
`key`, `session`, or `key_session`, plus the optional profile name. It is
bound by the validated endpoint policy, not the generic transport. The
shape computes the portable stable affinity digest from endpoint, model,
shape and request scope, applies only the appropriate generation root fields,
and excludes cache affinity from count/compact wire schemas. Known replay
control fields are stripped from protocol envelope copies before they are
sealed; raw message history and tool-owned payloads are preserved.

### Responses explicit and hybrid marker compilation

The shape option `cache_marker_policy` carries `mode`, `gateway`, and
`lookup_limit` (4 or 52 for explicit, 2 for hybrid). The incremental
candidate fold retains at most the configured recent limit plus fixed
coordinates. It is pure candidate selection, not another asynchronous
state machine. A canonical byte slot is produced only when a fresh item
is sealed, with the exact source pin and structural block-closing offset.
The request-local generation projection attaches the shared sealed marker
fragment at selected coordinates, preserving the original L allocation.
With shape ABI 28 / host SO 27, the generation receipt also owns a sealed
wire description. Its ordered unit digests and component hashes are generated
incrementally, alongside final wire items. Reused immutable slices are compared
by identity and skipped without rescanning L. The resident facade retains one
native description per cache scope and consumes bounded typed comparison
facts; only an explicit compatibility-route transition exports unit digests
and lengths. The full-body SHA is explicitly unavailable on this path rather
than manufactured from component digests.

The default direct route admits supported Responses explicit/hybrid generation
only when marker projection, wire diagnostics and complete provider evidence
are all available. Heartbeat reuses the previously admitted frozen prefix;
semantic compaction generation consumes its claimed epoch against the actual
prepared marker receipt.

Shape ABI 29 / host SO 28 also admits the supported official Responses
standalone /compact route. Its explicit policy is operation-local: the
shape reclassifies the logical preamble and the rest of the closed source,
omits configuration updates before selecting coordinates, and applies
markers to the actual compact schema. It uses a separate projection purpose
from raw source Count so that a previously retained count wire (including
raw replay controls) cannot masquerade as the normalized compact wire.
The marker-only projection does not compute unused generation digests.
Hybrid compact retains the ordinary compact schema. Typed prepared marker
counts travel through the existing host stream receipt, not a new
lifecycle state, and do not install generation cache evidence.

Shape ABI 30 / host SO 29 keeps the same marker endpoint mount for
Generate, Count and Compact. Count selects the raw auxiliary projection
purpose without inheriting generation marker controls. A raw Count may
borrow the exact frozen generation L as a disposable inspection only if
no protocol replay controls were removed; a divergent active prefix is
rebuilt independently from that L. A divergent L uses a separate lazy raw
projection. Neither path can replace the generation cache or its retained
diagnostic unit pins. Raw replay is still represented in diagnostic hashes,
even when known controls are removed from the actual generation wire.

### Chat Completions explicit/hybrid marker wire (image ABI 31)

The lower Completion shape accepts the native OpenAI-style marker policy
with the protocol's 4-marker explicit or 2-anchor hybrid limit. Its
candidate fold observes semantic message spans while the raw Chat codec
merges adjacent system strings and user arrays. A marker coordinate names
the merged row and exact block, including an interior continuity block;
tool-call closure and the dynamic cutoff remain the same bounded policy.

The raw merge seam and normalized upload are different views of the same
owner. A string seam retains escaped immutable text fragments and its
trailing whitespace separately; the final wire wraps those fragments in a
text block without rebuilding their content. Array seams retain block
closing offsets in their original pins. Finalizing a row transfers those
pins and exact offsets into the lane's immutable row manifest. The
request-local overlay inserts the shared marker fragment only at selected
coordinates. A newly inserted request-local root-instruction row does not
renumber or rewrite the cached body. A failed storage prepare leaves the
previous projection intact. Python's Unicode whitespace merge is used at
both contiguous and frozen string boundaries; malformed discarded input
still refuses explicitly.

The lower wire path is parity-tested, including split and active native
inputs. Default Chat marker admission remains fenced until it also
publishes exact prefix fingerprint and raw wire diagnostic receipts.
No synthetic estimate or missing evidence is treated as a successful
resident cache plan.

### Chat marker prefix evidence (image ABI 32)

The same row emitter now feeds an independent, retained prefix-audit view.
It stores rolling canonical SHA-256 states at the bounded candidate sites,
not a second materialized history. Array appends extend a single open-row
digest; the open string keeps start, trimmed and complete digest states so
Python's whitespace merge semantics do not require reading the old text.
The selected fingerprints include all completed provider row fields and
exactly the prefix of the selected content array. The root guidance is part
of the audit cache key, unlike the independently retained wire body. A
changed head necessarily invalidates the sequential content digest; the
actual frozen upload pins are still reused.

The evidence contract distinguishes `input` and `messages` roots, including
empty receipts, and preserves raw pre-normalization span lengths separately
from normalized cache-boundary token estimates. In Chat these estimates
can legitimately differ, even with the normalized boundary larger than the
raw context. Wire controls removed from replay contribute to the original
raw span estimate but never enter the clean fingerprint.

Default Completion marker admission is still fenced: the raw merged-row
diagnostic description and its component attribution are a separate
required proof, not inferred from the bounded cache-marker receipt.

### Chat raw wire diagnostics (image ABI 33)

The same native Chat audit row emitter now owns the portable diagnostic
unit description as well. An authored array row emits its envelope and
blocks once; an appended block combines the first row owner's region and
its own semantic region. A merged system string is one unit. Two candidate
group digests (original region and mixed/unknown) retain its ordered JSON
seam, so attribution can change even when the text merge keeps all its old
bytes. Separate start/trimmed/current states permit whitespace replacement
without retaining or rescanning the original string. Root guidance follows
the actual raw row's ownership, including unclaimed inserted rows. Replay
controls are present in this raw diagnostic view, even when they are absent
from the clean upload and normalized prefix fingerprints.

Frozen unit descriptions use immutable `WireUnitSlice` pins; the comparison
skips shared prefixes instead of walking their individual records. The
shape returns both marker and diagnostic receipts before the first pull.
The resident automatic marker route remains fenced until the Chat provider
response evidence and plan/admission integration are verified against the
portable route. Shape admission is not inferred solely from wire receipts.

### Native Chat provider evidence and automatic marker admission (image ABI 34)

Chat's shape decoder owns inclusive-cache provider accounting, using the
same field-aware alias fold as Responses rather than a strict subset of
valid counters. Partial observations preserve earlier fields, terminal
reports can revise counters, and invalid/negative values remain explicit
usage anomalies with their raw evidence. The compile-time selective SSE
parser retains only the known identity, usage and diagnostic subtrees;
provider evidence is published as typed observations alongside semantic
content, and terminal failures retain prior evidence. Provider sequence
filtering is independent of semantic tool/response acceptance.

The native default explicit/hybrid Chat route is now admitted only by an
image that owns marker selection, raw wire diagnostics and provider
response evidence together. The cold endpoint policy includes the concrete
wire shape; receipts are checked against that root and exact admitted
message coordinates before the first pull. Chat and Responses keep their
own marker ordering, context-estimate and keepalive contracts. The native
Chat route never manufactures a Responses keepalive capability. Old images
and explicitly selected compatibility requests remain on the portable
route before transport, not as a post-submission fallback.

### Anthropic economic cache ledger

`shapes/anthropic_cache_book.hpp` defines the native owner-loop contract for
stateful Anthropic explicit caching. It takes a shape-owned indexed span
resolver (three regional target lookups, at most two prior-ID lookups,
and a cold fingerprint-rename lookup only on a missing ID). It never
requires a reconstructed Python span array or decides whether a provider
reported a cache hit. The bounded four-slot plan owns typed root/path,
TTL, label and economic decisions. The original anchor/frontier epochs,
minimum and incremental-credit economics, priority/deduplication and
same-fingerprint rename behavior are preserved.

A scope incarnation and plan sequence identify the exact pending plan.
Jacquard defines prepare/admit/success/fail/retire topology. New prepare
supersedes an outstanding receipt; only an admitted current success can
commit credit, and a candidate promotes only when actually applied to
wire. A failed resolver, unrepresentable extent or invalid receipt cannot
publish partial data. A scope retirement/eviction cannot authorize an old
receipt against a newly created scope. The age index bounds owner memory.

The ledger deliberately does not yet claim default Anthropic admission.
Its production consumer will be the retained native shape span/marker
compiler; the differential driver uses portable encoded facts solely as
the independent test oracle. No new permanent Python hot-path facade has
been introduced for this intermediate contract.

### Anthropic economic wire (opt-in lower contract)

`anthropic_cache_evidence.hpp` publishes the typed plan, exact applied
semantic IDs, source paths, prefix/context estimates, and bounded lookup
evidence. It is distinct from the stateless Chat/Responses marker
receipt. The typed `GenerationCacheScope` separates the portable
scope-turn identity from the frontier epoch input; it is not an
untyped metadata escape hatch. ABI 35 fences the changed closed
service vocabulary.

`anthropic_span_audit.hpp` observes the actual provider rows while
the converter authors them, retains rolling raw canonical SHA states
at semantic boundaries, and binds the root parameters at prepare.
Its immutable batches retain historical ID lookup, while current
regional selection is bounded. A missing ID may trigger the portable
fingerprint-rename search. Raw replay cache controls are part of the
prefix evidence. Each raw system block is retained separately for
canonical suffix binding; chronological digest state is not rebuilt
from full history.

`anthropic_wire_sites.hpp` retains raw upload chunks and structural
insertion/replacement coordinates through the open row seam. The
marker plan overlays only those selected ranges, preserving all
unselected bytes (including original replay controls). Distinct
semantic boundaries may address the same physical target; final TTL
matches the ordered portable injection, and applied IDs remain
semantic evidence. Count uses the isolated raw projection purpose,
without marker injection or book settlement.

This lower contract is explicit opt-in; the outer accepted-response
and production diagnostic/provider evidence contract is still
required before default native routing. A completed lower stream is
not itself a grant of L1 acceptance.

### Physical join versus accepted generation

The generated `AnthropicCachePhase` now separates `Submitted ->
Joined -> Settled`. A physical successful terminal proves Join only;
the book's success transition requires the current joined ticket and
the exact applied marker receipt. Neither Join nor discard can change
economic credit. The prior shape stream lifecycle still owns and
joins the lower transport; after successful physical join it keeps
only the bounded acceptance slot (releasing decoder and byte buffers).
`Close` carries a typed `GenerationDisposition`, defaulting to
discard. Acceptance before a successful physical join is refused.
Closing or cancelling without acceptance releases the pending ticket;
stale tickets never grant cache credit.

The native host's `accept_stream` operation settles on the original
bound shape image, not an endpoint name rebound to a newer generation.
Direct and retained `Generate` commands carry the same typed
`GenerationCacheScope` separately from message metadata. Model ABI 36
and host SO version 35 fence the changed service/host contract.

### Anthropic provider accounting

The low-level Anthropic decoder uses the shared field/alias accumulator
with an exclusive-cache input convention. The normalized total is raw
input plus cache read and cache write; the raw input remains the uncached
amount. All arithmetic has explicit representable-extent checks.
Partial/final usage follows the portable last-field authority, including
negative/invalid counter diagnostics, cost, reasoning and reported zero.
A provider rejection retains its original failure kind and detail even
if its reported accounting is unrepresentable.

Selective SSE parsing projects reporting identity, sequence, usage and
the three allowlisted cache-diagnostic fields independently of block
semantics. Nested evidence is observed before outer evidence, and stale
provider sequence reports cannot revise counters. Malformed-event
reporting is a cold path. The raw provider identity remains subject to
the semantic stream guard; the accepted response publishes the normalized
authoritative reporting identity. The final response owns usage rather
than duplicating it in the terminal evidence envelope. A partial or failed
response still publishes the latest valid usage receipt.

Model ABI 37 and host SO version 36 fence the complete Anthropic provider
evidence capability against old dynamic shape images.

### Anthropic raw diagnostics and admission evidence

`anthropic_wire_diagnostics.hpp` retains ordered raw diagnostic
units and group SHA state, distinct from the sorted prefix fingerprints
and marked upload. Once a chronological row is authored, its first
semantic author claims the envelope and all blocks. A later merged
span claims only the last cacheable block (which can precede trailing
thinking blocks). The open target carries original/mixed attribution
SHA branches and an immutable descriptor tail; advancing the target or
closing the row commits the selected branch. No duplicate raw frozen
payload is retained.

The root-bound diagnostic cache is independent of the upload projection
so a changed guidance root can rebuild the ordered diagnostic hash
without invalidating the sealed upload. Stable guidance reuses pinned
L and active units; only the small new tail is authored by each
projection. Full-body wire hashes are not claimed by this incremental
diagnostic receipt; it preserves the raw component/unit hashes and
exact native comparison contract.

ABI 38 / host SO version 37 carry the exact typed economic ticket,
track plans, bounded marker points, their structural parent identity,
applied semantic IDs and context estimates, together with the owning
wire-description pin. Host receipt construction does not export the
full diagnostic unit sequence. Python validates the bounded envelope
and native comparisons stay on the pinned data.

### Turn-close retirement

ABI 39 adds a cold `RetireCacheTurn` command to the common service
contract, with a typed count of retired scopes. The FF host first fences
admission and acceptance by turn, then uses detached registry settlement
pins for both active and old retained images. Stateless shapes retire no
scopes; the Anthropic owner retires matching scopes via its generated
Book relation. The host's bounded turn guard has no economic state.
Registry collection cannot unload an image while that command retains
its service pin. Duplicate turn retirement is idempotent; a refused
continuation is a typed error rather than a successful partial result.
`AnthropicTurnRetirementSafety` composes two generated Book machines
to verify the closed-turn admission/acceptance fence and completion
of retirement for captured images.

### Native economic observation

ABI 40 publishes the bounded Book observation at preparation, and a
typed settlement receipt on the exact accepted close. A credited
receipt contains the post-commit track state; a stale receipt has the
original ticket and no observation of another scope. The read-only
Book lookup checks incarnation and sequence. No additional lifecycle
state machine or independent economic decision path is introduced.

### Native Anthropic heartbeat wire carrier

ABI 41 extends the common service with typed prepare/drop keepalive
commands and a provider-only terminal observation. The Anthropic
converter constructs both immutable manifests during the exact
generation prepare. Root numeric and array-end edit coordinates are
isolated by the wire writer rather than found by rescanning serialized
history. The heartbeat reuses every byte pin and does not touch the
economic Book, even after the original turn retires. The accepted
current capture epoch publishes one carrier; a prepared heartbeat
rechecks its exact carrier at the existing generated stream's Submit
transition. The composed `AnthropicKeepaliveCarrierSafety` model
uses the generated Book and stream relations for those guards.

The shape-side authority is opt-in until host endpoint-generation
binding, compact proof and native endpoint keepalive admission are
connected.

### Exact host heartbeat token

ABI 42 adds the host prepare/drop commands and accepted-close token.
The host owns one resident offer identified by its exact generation
pin and shape ticket. It checks capture authority on acceptance and
checks the offer again before the heartbeat stream's first pull.
Generation replacement and retirement revoke matching offers; a stale
drop cannot remove a newer offer. The unchanged generated stream and
generation relations are composed in `NativeKeepaliveHostSafety`.
Scheduling expiration and compact-prefix proof are separate obligations,
not assertions of the host token topology.

### Native compact claim

ABI 43 introduces a host-only compact token in the resident cache
scope, resolved to an exact shape ticket at admission. It is consumed
at host stream reservation and at shape prepare. The existing generated
relations are unchanged; `NativeKeepaliveHostSafety` now also checks
claim identity and single-use consumption. Wire proof is a separately
tested guard, not a new state machine.

The shape compares bounded canonical marker summaries first. Only
ambiguous/raw-control cases parse the immutable old and next manifests
through a synchronous chunk iterator, compare the original last
physical boundary, and normalize protocol envelopes. Nonmatching
prefixes refuse before any provider submission.

### Automatic endpoint admission

The complete ABI 43 Anthropic economics/host/carrier contract is now
consumed by the default direct endpoint route. Python retains only
the opaque resident capability and cold affordability/expiration
policy. Heartbeat uses the exact shape carrier and provider-only
terminal receipt; transient compact consumes the native claim without
retaining a new resident anchor. Older/incomplete images remain
negotiated before any native submission.

### Native Gemini provider reporting

ABI 44 publishes complete Gemini Interactions provider evidence over
the existing Activity/Completed/Failure observation vocabulary.
Selective root DFA fields feed a shared inclusive accounting owner,
including nested/outer identity, safe cache diagnostics, partial
usage and ordered provider facts. Semantic step admission and replay
remain governed by the unchanged generated interaction-step machine.
Valid-but-rejected JSON is inspected only on the cold refusal path
to preserve already-reported provider billing evidence.

### Model-owned Gemini continuation (image ABI 52 / host SO 52)

The independent `gemini_assembly` binds an erased continuation factory by
read Lease. Each mounted service generation owns one bounded parent book.
The shape owns incremental canonical input/root evidence and immutable
wire cut coordinates; the parent book selects only an exact accepted
message identity, scope, root, extent and digest with a nonempty suffix.
It cannot invent a coordinate, and the shape checks the returned proof
again before slicing sealed bytes. A matched parent inside a frozen
segment does not require scanning or materializing the segment's JSON.

The existing FF/Portal shape stream lane retains the exact full request as
a one-shot fallback. After physical join, only an explicitly recognized
404 stale-parent response may transfer that request to the generated
`Retry -> Prepared` edge. Cancellation, unrelated rejection and the
second failure do not retry. The stale parent is retired from the book.
Actual wire send extent and chaining mode accompany each HTTP-head
receipt. HTTP itself knows neither the provider nor the policy.

The model book observes a joined, exact STOP/TOOL_CALLS replay, not a
durable history commit. Future reuse still requires an actual eligible
replay identity and exact projected history proof; an observation alone
does not grant authority to change history. Semantic compaction purpose
and legacy metadata-derived scopes remain explicit admission debt.

ABI 53 / host SO 53 adds a provider-neutral typed generation context to the
same Portal Generate receipt contract, including retained measured input.
It conveys the request purpose and a legacy logical scope only when the
canonical scope is absent. The model may use previously proved parent
lineage for a semantic-compaction request but never remembers that result
as a parent. Canonical scope remains authoritative. No provider payload,
generic metadata, or untyped configuration is added to the resident
request path.

### Model-lane WebSocket capability (image ABI 54 / host SO 54)

Every composed binding now receives the independent erased WebSocket IO
factory alongside HTTP and wire storage. The resident's owner-loop socket
table uses a Lease-protected owner cell and monotonically issued identities;
the shape/service gets a unique owning capability. The factory enforces
the resident transport scope's proxy and CA configuration, not provider
rules. Stage and submit fail explicitly on capacity, wrong owner or
retirement. Unpublication precedes lower shutdown, and shutdown removes
all admission before cancelling the remaining lower operations.

`SocketAwaitable` accepts a Lease and an action by value. It borrows the
socket only during submission, then retains its intrusive receiver in the
FF frame until the actual lower operation resolves. Allocation refusal is
typed even in the exception-disabled build. This is generic plumbing, not
a Responses-specific transport or a completed OAuth route. The lower
WebSocket Jacquard machines still own connection and operation phases.

### Subscription wire policy (image ABI 55 / host SO 55)

The registered `chatgpt_assembly` owns an independent erased model wire
policy. Responses projection transfers newly authored wire items and the
root by value, and response validation receives a short read Lease.
System/developer mapping, tool namespace wrapping, outgoing function
namespace, subscription parameter omission and the completed-event
requirement belong to the model image. The shape retains its strict
structural decoder and exact raw replay. An unbound namespace remains a
failure on ordinary Responses images; the subscription model accepts
only its explicitly authorized namespace. Adaptation happens before
sealing L, rather than rewriting historical JSON on every request.
A subscription-specific HTTP fixture exercises the codec only; actual
WebSocket generation and OAuth admission are still separate work.

### Immutable WebSocket message manifests (image ABI 56 / host SO 56)

The generic `ws::Send` accepts either one contiguous message or an owned
manifest of immutable resident wire pins. The lower transport uses libcurl
WebSocket fragmentation for one logical message, with the type bit on
all fragments and continuation on all nonfinal fragments
([libcurl send contract](https://curl.se/libcurl/c/curl_ws_send.html)).
It neither parses provider JSON nor concatenates L. An incremental
UTF-8 validator checks text across arbitrary chunk boundaries before
submission. A bounded batch advances actual byte offsets, releasing a
pin only after libcurl accepts its entire fragment. Unsealed, empty,
over-budget, conflicting and invalid-text manifests are refused before
send. Lower cancellation detaches the action and all remaining pins.

### Native Responses socket generation (image ABI 57 / host SO 57)

The subscription assembly chooses the typed generation transport while
the Responses shape reuses its existing projection and selective stream
decoder. The socket backend implements the same erased Portal service
method table; it prepares an exact `response.create` chunk manifest
from pinned L and active R. A reusable FF socket awaitable drives
open, send and each receive on the resident's model lane. The Jacquard
`ModelSocketStreamPhase` relation tracks one lower action credit,
cancellation settlement and semantic terminal drain. The new socket
send receipt has an explicit byte count and no invented HTTP status,
including under filtered native presentation polling. Early acceptance,
binary provider messages, failed/incomplete terminals and unjoined
cancellation are refused. This initial operation closes the socket at
terminal; idle reuse, parent continuation and OAuth are still pending.

### Connection-affine socket reuse (image ABI 58 / host SO 58)

The model image supplies the reuse age policy (subscription: 55 minutes).
A service generation has at most one idle unique socket carrier. Probing
an idle carrier is an explicit generated lower-action phase; only an
affirmative open receipt permits sending. A negative probe retires that
carrier before a new connection is opened, while a failed/ambiguous
request is never retried. Timeout identity changes advance an epoch and
retire the previous idle carrier; already active old-epoch streams may
settle but cannot publish a new idle carrier. Concurrent requests never
share a socket, and the latest eligible successful completion replaces
the older idle carrier. Model-image retirement destroys its carriers.

### Exact connection-local parent continuation (image ABI 59 / host SO 59)

The model image owns a bounded continuation book keyed by logical scope
and exact wire root. Responses and Interactions use the same incremental
canonical input lineage and cut-coordinate mechanism. The Responses
socket projection records the digest over the transformed input before
sealing L; the frozen prefix is sliced by immutable chunk coordinates,
never rebuilt as a Python or JSON object on a later round. A remembered
parent is usable only if the current input proves the full accepted
prefix and the exclusive carrier last completed that same provider ID.
Full mode, compact purpose, unmatched source evidence and changed
scope/root/input are not eligible to seed or reuse an unproved parent.

A model-classified exact first-frame stale-parent error retires the old
parent and permits one full resend on the same joined carrier. No other
failure, later error or second rejection is automatically retried. The
generated phase relation and separate guarded retry model cover physical
receive settlement, first-frame authorization and fallback consumption.

Sealed complete UTF-8 wire chunks carry a validation receipt. A pinned
slice inherits it only at code point boundaries. The lower manifest
sender may skip revalidating these bytes while between code points;
arbitrary chunks and unaligned slices still use incremental validation
across fragment boundaries. No provider-specific data enters transport.


### Cold endpoint transport retirement (image ABI 60 / host SO 60)

The shared service table exposes DeactivateTransport, not a model-specific
socket operation. Host activation retains the selected published generation
and asks all other settlement generations to retire their transport state.
HTTP models have no extra exclusive socket carrier to retire. On the socket
owner the idle carrier is destroyed and the active timeout key cleared.
A queued old generation may settle but cannot republish its old socket.
A subsequent acquisition increments the binding epoch, fencing old active
carriers even if the timeout is unchanged. Projection and semantic replay
ownership are independent of transport retirement.

### Resident generic secret capability (image ABI 61 / host SO 61)

The host may configure one deployment secret-store identity before model
publication. Identity is not credential content. The native key derivation
and FF file transaction owner are provider-neutral and independently
documented in `../security/README.md`. Mounted images receive the erased
SecretIo capability alongside HTTP, WebSocket and immutable wire storage.
The host does not know account profile semantics. Actual access strategy
binding is a model-image responsibility.

### Model-owned subscription access (image ABI 62 / host SO 62)

The model assembler can now wrap the erased Responses service in an
independent access decorator. The typed access authorization is attached
to Generate before the shape operation; the socket converter appends
those generic headers and compares the opaque connection-binding
identity with the active timeout epoch. No resident provider selection
or raw token is involved in the retry/evidence interface. A credential
refresh joins and durably commits before inference can be authorized.

Provider-specific error classification and usage pause are owned by the
model image. A quota failure retains its pending settlement credit until
the secret-store receipt joins; Close cannot bypass this credit and
Cancel cannot falsely report durable pause. ResumeAccess is a common
erased control operation; unsupported model services refuse it. The
failure receipt carries typed access evidence, including pause
persistence status. An actual first WebSocket payload has a separate
activity receipt, preserving timing without fabricating HTTP status.


### Explicit portable handoff (host SO 138)

A semantic compact request may carry a typed target catalogue binding
and measured target history budget. This is distinct from the selected
assembly's ordinary compact mode: an explicit human-confirmed portable
checkpoint may use semantic continuity on an opaque-mode source, without
changing that endpoint's normal compact policy. The native host checks
current owner/generation, distinct endpoint, committed target route and
mount at preparation and bound generation. The unchanged source
catalogue/active-route and exact detached compact seal remain required.
The resulting seed is semantic generation authority only, not an opaque
compact attempt or a model selection token. The ordinary model policy,
shape SO and access mechanisms continue to supply the actual request.
The Dialogue owner alone composes the durable compact receipt and fresh
target assessment before the original selection CAS. Image ABI is unchanged.

### Fixed successor seal for native opaque Compact (host SO 139)

Catalogue preparation for the standalone bound no-pending-R program
requires a second exact frozen input containing only persistent
system/developer text. The attempt retains that seal independently
of the original source. The retained seed, source-count and description/
submission guards check both identities. The bound program owns the
attempt from catalogue preparation, not only after its start; legacy
direct compact effects and public manual begin cannot drive that route.
The existing authorized Compact admission and carrier state machines
do not change.

The model-side successor builder uses the retained fixed range and
the actual validated opaque result. The Responses shape compares the
marker-covered source preamble with that range: unchanged items are
suppressed, changed items retained. No second JSON codec or provider
logic is introduced outside the shape. The measured successor's exact
request pin and joined count still determine the finalized bound. Legacy
pending-R and detached replay comparison remain distinct. Image/IR ABI
are unchanged.

### Estimated reminder deadline (host SO 158)

The Model lane's coherent cache configuration/observation receipt now
contains a typed optional deadline outcome. The settings snapshot and
the observer are read on the same lane; the actual monotonic sample
used for that observer determines the absolute notice/expiry instants.
A delayed consumer or a configuration read cannot renew the anchor.
Only an exact, valid, eligible, sufficiently large observed context
can produce a deadline plan. Arbitrary-width setting decimals are
compared without narrowing; a very large lead schedules immediately,
while a very large context minimum cannot cause integer wraparound.

The detached key records the catalogue generation, scope, binding,
epoch and endpoint. An expiry/notice consumer must compare a fresh
observation against that exact key and the selected mode and must
honor the original absolute expiry. Initial scheduling admits at
least a whole second, as the legacy estimated scheduler does; a due
callback can recheck a positive fractional second remaining. This
outcome is evidence for an estimated human notice, not a cache hit or
a keep-alive/Compact authorization. The separate economic keep-alive
owner remains authoritative for paid actions. Scheduling, physical
notice/card delivery and retirement belong to the installed Native
Reminder owner, separate from this Model lane projection.

### Shared replay compatibility catalogue (Portal replay view 1)

The persisted standalone endpoint compiler and the strict selected Model
service use one native value compiler for replay compatibility. A cold
read-only binding observation obtains the resolved URL, access profile and
replay family from the actual mounted image; an image without a declared
cold replay plan gets exact-origin/assembly compatibility only. Matching
families additionally require the exact shape, normalized URL, auth,
credential reference, access profile and declared image replay contract.
Former endpoint aliases require the current origin digest and cannot shadow
an actual current endpoint. Duplicate endpoint/alias identities are explicit
refusals.

The selected service compiles the immutable compatibility view when composing
or refreshing the catalogue, and publishes it only with an accepted catalogue
receipt. Subsequent request, switch, metadata and cache projections consume
that view, not a second provider-family heuristic. The typed binding policy
Portal receipt is version 2: it includes the optional cold SO descriptor.
The replay view contract is version 1. The selected Role without a local
model host keeps portable metadata hints; it does not acquire local replay
or provider authority. Manager admission remains authoritative. Legacy
Python comparison stays independent for parity, not strict-path fallback.

### Published selected catalogue configuration identity (Portal contract 1)

The selected strict Model facade now obtains the endpoint configuration
stamp while constructing its detached replay catalogue candidate. The
native codec projects the fixed configuration fields from a validated
endpoint DTO, the exact adapter identity and ordered replay bindings.
It preserves the historical sorted ASCII JSON digest, including the
spacing, Unicode escapes, arbitrary-width integers and signed floating
zero. The open capability object is consumed only by the cold converter;
no Python object or borrow survives that call. The strict binding retains
one stamp per published endpoint. Switch, policy, replay and budget
consumers reuse it; an endpoint/adapter outside the published snapshot is
stale, not grounds for recomputing an unpublished identity. The legacy
configuration digest remains independent for parity. The standalone
persisted catalogue retains its own native source-stamp representation.

### Selected strict cold binding declaration (typed Portal policy 3)

At catalogue composition the selected strict real endpoint must return
its actual cold SO descriptor. In addition to service/replay identity,
this receipt carries typed history admission, the five public instruction
capabilities, reasoning-context policy and output-recovery declaration.
The selected facade retains it with the exact adapter and uses these
facts for the common Model catalogue publication; it does not reconstruct
history permission from shape and hook names, parse recovery settings a
second time, or re-query the SO for warm public metadata. An absent cold
descriptor refuses candidate publication. The only explicit exception is
the existing local stub fixture; portable nonresident inspection can
still use the old non-cold binding query.

The default recovery attempt count is supplied from the actual runtime
configuration on cold observation. Nested recovery declarations override
the outer value even when explicitly null; invalid attempt values use the
configured default. The standalone persisted catalogue uses the same
builtin SO cold compiler. This extends the detached descriptor receipt,
not the provider submission or access contract. Dynamic request overlay
policy remains a separate observation when needed by detached clients.

### Shared catalogue row compiler (Portal facts contract 2 / Host SO 166)

`catalogue_facts.hpp` is the single value compiler for the common
`HostEndpointFacts` projection. The independently compiled persisted
catalogue constructs a typed declaration from its validated storage
inventory and attached image plan; the selected strict Portal facade
submits a sealed endpoint DTO, its already bound SO facts, and the
published replay/digest values. The same C++ implementation creates the
replay, effort, generation, budget, recovery, cache and presentation
facts. It preserves ordered replay bindings, exact configured decimal
presentation, and the opaque open capability JSON document. Native
reminder identity is compiled from the same five canonical values; the
selected edge passes the historical Unicode-lowered provider spelling.
A missing/malformed receipt refuses the candidate before publication.

The selected facade now submits tagged cold declarations directly in
the existing catalogue update command. Portal compiles them into owning
HostEndpointFacts before transferring the batch to the FF Model owner.
There is no C++ -> Python -> C++ row roundtrip in real catalogue
publication. The detached row exporter remains a diagnostic/low-level
fixture operation. Invalid or digest-refused compilation carries a
typed compile refusal on HostCatalogUpdate; the existing owner checks
the exact generation first, then returns the current catalogue count
and refuses before any retirement or publication. The independent
C++ path consumes the same owning value and additionally attaches its
bound mount/access source. Neither compiler grants provider execution
authority. The explicit local stub fixture retains its legacy projection.
The Host SO 166 layout and facts contract 2 require matching artifacts;
model-image ABI is unchanged. The selected outer Python composition
remains a separate integration obligation.

### Bound mount options (Portal binding receipt 4 / mount options contract 1)

The selected strict binding consumes the actual cold mount options declared
by its model assembly. Model-specific static options (cache, effort, access
descriptor and image options) no longer have a second Python constructor.
The facade retains its existing access admission and connection identity
boundaries; it does not resolve credentials or build shape-specific access
headers for a strict mount. `mount_options.hpp` compiles only detached scope
and replay inputs, intersects already-declared optional carrier flags with
host capabilities, and uses the same replay option binder as the independent
catalogue. Invalid input or a conflicting preauthored replay declaration
returns an explicit refusal instead of silently replacing it.

The Portal receipt carries the opaque serialized cold options and the typed
presence of the compact marker policy. Native returns serialized options
directly to the mount contract; a competing options dictionary is rejected.
Warm exact policy commands reuse the retained sealed spec and cold inputs;
unchanged plans reuse the existing mount pin without recompilation. This
does not alter provider wire protocol, model image ABI, Host SO 166 or
generated state topology. Portable legacy fixtures retain their separate
configuration path. The selected outer Python composition remains unfinished.

### Cold strategy declaration admission

The built-in assembly validates explicit continuation, instruction, sampling
and reasoning-context enums as part of strict binding. An absent value
follows the assembly default; an invalid explicit declaration is a typed
refusal, not a default selected by the string accessor. Explicit null
sampling/reasoning context retains its established optional meaning.
Turn-scoped instruction admission consumes the very flags compiled by the
selected shape/model policy; it has no duplicate vocabulary of Claude
models or gateway addresses. Generic semantic Compact and valid
continuation settings remain admissible on other shapes where they do
not request an unsupported strategy; the route policy still rejects
unavailable native Compact operations. Non-strict portable comparison
behavior is unchanged.

### Cold binding of the remaining model data declarations

The selected composition checks model binding policy, switch advice, cache
lifetime and anchor-source contracts, budget planning and count receipt
versions, and immutable mount pin support through NativeModelDataContract
before the mutable Memory startup. The actual value compiler callables
(effort resolution, mount preparation, count settlement and anchor range/
read/identity operations) are retained by the admitted contract. Native
Host construction consumes that contract; it does not re-probe these
module attributes. Its bound-owner method validation additionally checks
the catalogue, policy, cache and budget data methods and joins the
constructed lane on refusal. This is admission of the existing data
surface, not a change to the model/transport or execution lifecycle.
