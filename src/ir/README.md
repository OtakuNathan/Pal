# Native semantic IR (first value-authority slice)

`pal_native/prompt_ir.hpp` is the common provider-neutral value schema. The
semantic message parts are a closed `std::variant`; Message, ToolCall,
ToolResult, snapshot references, generation policy, usage and Response have
explicit members. Replay shape identity is open (a typed identifier), so a
new external shape need not change the resident schema. JSON remains only in
explicitly open extension values (metadata, arguments, schemas, replay
payloads, structured results). Ordered JSON preserves map insertion order.

The canonical Python serializer in `pal.llm.serde` is the compatibility input
for this experimental boundary. The parser uses nlohmann's public SAX parser
and one ordered DOM sink, then moves extension fields into typed structs. It
rejects duplicate keys, nonrepresentable integer values, unknown semantic
fields/part tags and invalid role/scope/artifact authority. This is a strict
canonical value boundary, **not** a new legacy-journal import or migration
format. Depth, byte and node bounds are explicit. The base-record history pilot now stores these typed values; legacy
composition remains the default and no existing runtime history is
converted automatically.

`NativeValues` seals typed native values and creates the immutable owning
`Ref<T>` in the common IR library. Only the sealing factories can construct the FF lifetime pin. Shape
images cannot accidentally export a deleter located
in a `.so` that may be unloaded. A ResponseRef remains usable in native
history after its supplying shape module retires. The request takes a sealed
message batch without copying it across invocations. The pin carries a single immutable payload. Recursive or incomplete
values use a typed immutable box constructed by the same factory. Each
identity retains only a Jacquard retirement signal. Releasing the final pin
retires that signal, and a later seal at the same address cannot match it.
Use the pin across owners and the shared Lease for batch reads. A local
projection obtained from `get()` must remain within the pin's lifetime.

IR SO 37, model ABI 109 and host SO 177 require rebuilding the model images
and host together. The wire format, frozen prefix contents and checkpoint
schema stay unchanged. A reserve hint is capped
and means expected *messages*, not a context window token/byte guarantee.

See the [model service boundary](../model/README.md) for the first consumers
of these values, including the derived frozen L/R projection described
below. The optional native L1 base/streaming-round owner consumes these values.
Production effective visibility, full provider codec semantics and
model-service integration remain subsequent steps. Do not claim a whole-Pal memory saving from an
isolated typed value roundtrip.


## Request owner boundary (IR 22 / model ABI 81)

The native semantic Request has no generic metadata member. Selected
model input consists of the sealed messages/semantic policy, tools,
explicit instructions and projection/affinity identities. A legacy
serialized request can retain local owner data in the separate
LegacyRequestRecord codec (pal_native/legacy_request_record.hpp).
The semantic decoder validates the legacy metadata container but never
retains its content; explicit record import/export preserves it without
passing it to any shape. The Python native input adapter emits the
semantic envelope only. Unknown local request annotations cannot affect
native route or budget selection. Real provider policy and protocol
validation remains in effect.

Message-level owner data and model-control separation is still in
progress; do not infer completion of that migration from Request
layout or the independent wire oracle.

## Provider diagnostics (IR 23 / model ABI 82)

Native decoders write provider diagnostics into MessageOwnerRecord, not
message metadata. The old durable/legacy record codec alone restores the
historical provider_response_metadata satellite. Model input and budget
fingerprint serialization exclude it. Diagnostic-only history changes
do not invalidate the model projection. The other owner fields and
ordered model controls still require the full Message cutover.

## Conversation provenance (IR 26 / model ABI 85)

Conversation origin and timestamp are typed owner annotations. Native
history authors them directly, and a cold legacy converter detaches them
from the message metadata map. The explicit durable record export
restores their old JSON representation, including non-string legacy values
and the distinction between absent and null. A combined interjection's
nested source records also preserve their own annotations.

The semantic encoder excludes the annotations. Model projection equality
ignores them while record equality includes them; changing provenance does
not invalidate a previously published model projection. This migrates
conversation provenance storage, not the remaining context and protocol
receipt fields in the full Message cutover.

## Interjection provenance (IR 27 / model ABI 86)

The native History Owner stores a merged conversation's source inventory
as typed InterjectionProvenance records with message identity, source-local
metadata, and optional conversation text. The legacy converter retains
noncanonical source arrays and other historical values as owner-only JSON.
The native interjection producer constructs the typed source vector
directly; only durable/legacy export reconstructs the old nested objects.
Both canonical and noncanonical source records are excluded from the
model semantic envelope and its projection equality.

## Continuity identity and historical channel annotations (IR 28 / model ABI 87)

Native Compact history now authors its conversation continuity identity
directly on the owner record. Historical channel sender, source metadata
and legacy control payload fields are opaque archival values in that same
record. They do not participate in model encoding or model equality.
Channel ingress still strips private fields and owns control interpretation.
The durable compatibility converter restores the old representation,
including nested interjection source records and absent/null distinctions.

## Summary archive references (IR 29 / model ABI 88)

Recognized text and native-window summaries move their existing
`conversation_history` reference into the conversation owner record.
The compact operation identity is a typed annotation, and all remaining
legacy reference fields are preserved opaquely for durable roundtrip.
The semantic request does not carry this reference. The passive archive
index reads the typed identity; malformed reference values remain
detached archive errors. Unclassified summaries retain the previous
metadata and admission behavior.

## Text summary document (IR 30 / model ABI 89)

The recognized text-summary schema and kind are now a `TextSummaryRecord`
inside the conversation owner, not fields in its model metadata. The
kind is a closed native enum. Optional summary/continuity/candidate and
diagnostic document values remain opaque for old checkpoint roundtrip,
including null versus absent and nested value precision. Only the cold
record export reconstructs the original document fields. Unrecognized
summary schemas, message roles and unrelated metadata retain their previous
admission behavior. Record equality includes this typed document and the
separate summary archive reference; model equality excludes both.

## Frozen effective L and current R

A native `Request` optionally carries a `FrozenLeftRef`; when present its
`messages` batch is R only. Each L node has a cut/incarnation/generation
stamp and a sealed closed-message segment, plus a reference to its previous
immutable node. A promotion publishes a new descendant, checking monotonic
cut identity and closed tool protocol only for the new segment. Replacement
or reset publishes a distinct root. Node depth is bounded; the derived
view is not a second HistoryRoot writer.

The native core creates the owning control block. Each node has one stable
Lease read domain and exposes only scoped `read` callbacks; returned values
are restricted to scalar or owning value types. A read lease expresses
access, while the immutable Ref pins lifetime. No module-local deleter or
mutable alias becomes history ownership. Actual L1 promotion/install/reset
authority, accepted-message identity across segments, and the effective
compiler visibility boundary remain with the existing history owner until
production integration.

Only the explicit canonical `encode_request` compatibility/debug path
flattens the chain. Native request admission and hot Generate do not.

## Explicit IR errors and exception-disabled evidence

Every fallible parse, decode, encode and NativeValues seal operation now
returns a nodiscard `Result<T>`: either the actual typed value or an
`Error` with a syntax/limit/schema category and a static, payload-free
diagnostic. Validation short-circuits on the first failure. A failed seal
never publishes an owning Ref or modifies an existing frozen chain.
SAX callbacks return false on rejected syntax, duplicate keys, depth,
node count and numeric range; they do not throw or turn invalid input
into a default JSON value. The sealed enum/usage checks also protect
native typed producers, not just canonical JSON inputs.

The separate `native_ir_noexcept_driver` compiles both the IR implementation
and its standalone consumer with `-fno-exceptions`; a compile-time guard
rejects an exception-enabled build of that target. Run the same canonical
IR and malformed-input tests against either driver:

```sh
cmake --build build/native-model --target native_ir_driver native_ir_noexcept_driver -j1
PAL_NATIVE_IR_DRIVER="$PWD/build/native-model/native_ir_noexcept_driver"   python -m pytest -q tests/isolated_demo/developer/test_native_prompt_ir.py
```

The current shared IR/model image build still uses a consistent
exception-enabled nlohmann compilation mode; mixing different inline
JSON configurations across those images is not the target design.
Legacy nested shape decoders temporarily adapt typed IR outcomes at the
explicit shape boundary. Allocation failure of STL/nlohmann/Lease storage
is not yet a recoverable bounded-allocation contract in the isolated
exception-disabled executable. Do not take input-rejection tests as an
OOM-safety proof or a claim that all native modules compile with exceptions
disabled. Open JSON and string fields constructed by native producers still
require a canonical-value/serialization admission audit (for example nonfinite
JSON extension values or invalid UTF-8 manufactured directly in C++); the SAX
input checks do not prove that separate boundary. This slice does not add or alter a state-machine transition
relation.

The execution result policy shares the existing `ir::Effect` enum through
the lightweight `pal_native/tool_effect.hpp` header. Its type identity,
layout, ordinals and provider/history serialization are unchanged. This
does not require loading JSON or a shape module to reduce a tool result's
effect and retry semantics.

## Shared lexical token contract

The scalar JSON lexer now exposes `pal_native/json_tokens.hpp`. It owns
lexical syntax validation and the raw-NUL and byte boundary, and emits
tokens to a synchronous `JsonTokenSink`. The existing canonical ordered
DOM builder and the new compiled Responses envelope parser both consume
this contract. The shared IR library owns numeric and string decoding,
UTF-8 validation and the SIMD classifiers. The bounded grammar binds
each concrete sink through a C++20 concept and a single exclusive Lease.
Selecting the classifier once per input keeps SIMD variants independent
of sink types. The reference SAX path also binds the concrete sink. Sinks own their field,
depth, node and duplicate-key obligations and return typed refusals.
String values may be moved at the synchronous callback boundary; no
retained pointer or string view to scanner storage crosses it. Future
scalar/SIMD lexer implementations must produce equivalent token values,
error semantics and bounds. This is not a claim of SIMD throughput or of
eliminating all open replay JSON.


## Batched scalar, AVX2, AVX-512 and NEON scanner

The new scanner keeps one bounded JSON grammar source and compiles its
scalar and batched cursor policies. Batched policies classify each 64-byte
view once and compress string stops and non-whitespace locations into two
64-bit masks. The cursor consumes those masks monotonically with bit scans;
there is no full-document intermediate token tape or per-token IO wake.
AVX2 handles complete 32-byte chunks and a bounded scalar tail. AVX-512BW
uses a 64-byte masked tail load; neither backend reads past the input view.

On AVX-512BW the same masked load also checks unescaped UTF-8. Lead-byte
masks predict the exact continuation positions. Extra checks enforce the
second-byte bounds for E0, ED, F0 and F4. Only complete, validated scalars
inside a block may skip the scalar cursor. Initial continuation bytes and
incomplete trailing sequences remain stops. If the masks disagree, all
high bytes in that block remain stops so the grammar still reports the
first error in input order. JSON escapes and surrogate pairs retain their
existing handling. AVX2 and scalar dispatch are unchanged.

Little-endian AArch64 builds with NEON enabled select it automatically for
inputs of at least 64 bytes. Four 16-byte loads and pairwise sums pack the
comparison results into the same two cursor masks. NEON shares the UTF-8
continuation and block-boundary checks with AVX-512BW. Illegal leads and
E0, ED, F0 and F4 stay visible to the scalar checker. The last partial
block uses bounded scalar classification. An explicit request for
`JsonScanMode::neon` on an unsupported build fails before token delivery.

For performance measurements, run the following on the target machine
with a Release test build. The direct Responses benchmark compares scalar
(batch -1) with automatic dispatch (batch 0) using English and Chinese
samples. Use emulation only for correctness checks.

```sh
cmake --build build/native-release --target native_shape_validation_noexcept_driver native_responses_pipeline_benchmark -j4
build/native-release/native_shape_validation_noexcept_driver
build/native-release/native_responses_pipeline_benchmark --direct
```

The grammar emits the same owning token types and typed failures. It
validates UTF-8, JSON escapes (including surrogate pairs), number grammar,
depth, nodes and byte limits. Integers use checked native conversion;
floating values preserve the reference numeric domain. An explicit reference
mode retains the original scalar SAX scanner for differential tests.
Automatic mode selects the available vector backend before any tokens are
accepted, using direct scalar for frames shorter than one batch or for
machines without supported vector instructions. There is no replay through
another parser after a failure, and no global AVX compiler flag.

The first admission selected automatic mode only for the compiled Responses
envelope. After token and unchanged DOM-sink differential validation, the
canonical `parse_json(input)` entrypoint also selects it. This gives the
other provider codecs and open extension/argument values the fast lexer
without changing their DOM representation or semantic validators.
`parse_json(input, JsonScanMode::reference)` retains the explicit comparison
route, and the original two-argument `scan_json` remains the reference token
entrypoint. No fallback is selected after refusal. The shared IR library
adds the scanner entrypoint; deploy it together with the new Responses image.

The shape validation driver compares all available modes against the
reference token grammar, including all byte values at all batch positions,
Unicode, numeric edge cases, randomized valid/mutated envelopes, truncation
and a protected page immediately after the last byte. The same corpus also
compares canonical DOM values and serialized order across all scanner modes.
Run the CPU benchmarks with
`native_shape_validation_noexcept_driver --benchmark-json-scanners` and
`native_shape_validation_noexcept_driver --benchmark-dom-scanners`.

A frozen operation input seals its ordered message ranges once. The model
metadata view shares that inventory, including immutable message parts and
replay. It hides the enumerated history-local fields. Unknown fields remain
visible to the shape validator. The caller pins the frozen input for the
duration of synchronous reads. Explicit compatibility serialization applies
the same selection when materializing metadata.

Warm compact also composes exact subranges of immutable table/active pins.
Whole L batches keep their original publication token. A boundary inside a
batch creates a view of the selected extent, with an optional prompt-region
overlay rather than a copy of the message body. Overlay and effective
metadata selection are part of the range identity used by projection caches.
The resulting ordered R is an `ActiveInput`, distinct from a detached frozen
compact source, so it can be submitted behind a separately published L.
Raw and provider-facing views are checked for matching semantic content;
only genuinely external authored messages are admitted through JSON.
History compatibility readers remain lazy and do not define native wire
or budget inputs.

A warm range can also admit a detached response/compact value through
its typed pin and authored shell. Native validation reconstructs only
inside the native owner and checks the message and replay identity.
A standard metadata-only wire projection shares the sealed message
batch; raw and wire do not independently copy that payload. Separate
response-to-message sealing is still a native copy, not a zero-copy
claim about the original response owner.

The shared native message-slot decoder now admits independent response
parts/replay owners directly into inline model IR, including ordinary
budget, retained generation and effective-left compatibility publication.
It decodes only the authored JSON shell and attaches the semantic values
natively. Old compact output slots and native history range shells use
the same validation. No new state machine is introduced.

Recognized skill identity/title and prompt contribution provenance
(`source_provider`, `source_section`, `source_title`) now occupy the typed
`PromptProvenanceRecord` in the owner track. Recognized context kinds
are explicit. Noncanonical legacy annotation values remain lossless,
and unclassified metadata remains untouched. Ordinary messages allocate
no provenance vector storage. Exact durable export restores the old
fields; model projection does not consume them. Changing only these
values is an owner-record change, not a change in model equality.
Existing authored-context identity and protocol checks are unchanged.
The Message layout introduced image ABI 92 / IR SONAME 32 / host SONAME 129.
The subsequent native model control/retained preparation port requires
host SONAME 130; the subsequent bound catalogue opening requires host
SONAME 131 and bound selection control requires SONAME 132. The typed
cold endpoint declaration port requires host SONAME 133; compiled
endpoint policy inventory requires SONAME 134. Persisted catalogue
publication requires host SONAME 135 and image ABI 93 (new cold
model binding descriptor). The Message and IR layouts are unchanged.


### Cold JSON member lexemes

`split_json_object` is an additive IR library entry point for cold
persisted configuration. It uses the same bounded scanner grammar
(UTF-8, escapes, number grammar, depth/node/byte limits) with a separate
compile-time capture consumer. The result owns decoded member names
and exact JSON value lexemes; duplicate top-level names refuse.
Numbers in this raw capture mode are not converted to floating point.
The existing typed scalar/batched/SIMD and reference scanner contracts
remain unchanged. Actual policy fields still enter the strict native
DOM parser; purely opaque catalogue metadata can be retained verbatim.
No IR value layout or existing token sink ABI changes.

The additive `split_json_object_strict` entry point uses the same raw
capture grammar but rejects duplicate decoded member names at every
object depth. The durable Memory Review owner uses it to retain opaque
source and provider-result values while interpreting its actual typed
policy fields separately. The original scanner modes, existing raw
catalogue entry point and typed numeric restrictions remain unchanged.
