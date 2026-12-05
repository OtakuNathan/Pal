# Native shape protocol contract audit

Date: 2026-12-05. Trigger: real Responses stream refused at
`response.output_item.added.item.phase`. The 22-route loopback matrix
verified wiring, not the full provider grammar. A valid document example
that falls outside a local synthetic fixture is a release defect.

## Method and acceptance gates

The shape owns wire syntax and allowed semantic combinations; model assembly
owns model-specific extensions and policies. Neither transport nor the
resident may infer provider semantics. The independent Python codec is a
behavior oracle, **not a complete specification**. Official schema/reference,
published examples, and redacted actual provider traces are separate inputs.

For each supported request capability and provider API version:

1. Record source URL, date/version, wire type, discriminant, required and
   optional/nullable fields, alternatives, semantic meaning, request gate,
   replay retention, applicable sequence constraints, and disposition.
2. Classify each field or event: semantic output, replay-critical opaque
   evidence, accounting/identity, nonsemantic diagnostic, or deliberately
   unsupported capability. Unknown syntax cannot become an executable item.
   Benign envelope metadata must not cause a semantic rejection merely
   because it is new. Do not equate unhandled with ignored.
3. Generate positive minimal and complete examples, optional omission/null,
   each enum alternative and union branch; cover legal combinations and
   negative type/identity/order contradictions. Run both scalar and SIMD
   lexical paths on fragmented input and streaming and single-shot paths.
4. Compare terminal IR/parts/finish, committed items, evidence, exact replay
   and subsequent request, physical submission extent, and failure policy.
   Disagreements with Python require an explicit documented decision, not
   adapting the oracle until green. Include provider-specific extensions
   selected only by the bound model image.
5. Check generated Jacquard transitions independently of payload guards.
   An event topology proof does not establish that wire fields are complete.
6. Run synthetic offline contract tests, actual configured route matrix and
   approved minimal live provider smoke for each supported provider/API
   variation before declaring production protocol compatibility. Capture
   structure only or sanitized fixed fixtures; never commit private request
   history, credentials or raw actual model answers. No automatic resubmit
   after submitted/unknown provider failures.

This is a first-pass inventory of the current agent's text/function-call/
reasoning profile, not a claim that every vendor feature is implemented.
Native image capabilities should reject unimplemented requested output
modalities and hosted tools at admission; ordinary metadata, refusals and
terminal errors are not optional hosted-tool features.

## OpenAI Responses

References: [response resource and output union](https://developers.openai.com/api/reference/resources/responses/methods/retrieve),
[stream events](https://developers.openai.com/api/reference/resources/responses/streaming-events),
[assistant phase semantics](https://developers.openai.com/api/docs/guides/reasoning).

| Family | Wire fields and combinations (current profile) | Required disposition |
|---|---|---|
| Response envelope | identity/model/status, usage, output, error/incomplete_details, optional cache/diagnostic, instructions and provider metadata | Preserve identity/accounting; classify terminal; skip unrelated envelope metadata without materializing it |
| Item start/done | index, item id, sequence, item union; message role assistant, status, content, optional phase string/null | Validate lifecycle and schema; preserve raw item |
| Assistant phase | absent/null, commentary, final_answer; unrelated to user messages | **Fixed**: round-trip exact value; reject invalid or contradictory phase |
| Output text | output_text, text, annotations array, token logprobs array or optional/null | Text semantic; arrays now validated and retained in replay. Separate annotation-added events and complete citation/logprob union audit remain open |
| Refusal | refusal content block, refusal delta/done, refusal string | **Fixed**: visible text with exact refusal replay discriminator; mismatched text/refusal event rejected |
| Reasoning | reasoning item summary, optional encrypted content, optional reasoning content; summary-part/text and reasoning-text events | Preserve opaque replay; current native summary branch supported, reasoning-text distinction requires audit |
| Function call | id, call_id, name, arguments, status; argument delta/done; namespace where bound | Validate and commit only after completion; never execute unknown hosted tool |
| Terminals | created/progress, completed/incomplete/failed/error, bounded usage; content part and item closed | Explicit errors and accounting; examine every incomplete reason and content-filter state |
| Other output union branches | generated image/audio, hosted search/code/computer/shell/MCP tools, compaction and other beta output | Not implicitly executable. Each requested branch needs an explicit capability/profile and test; normal direct text profile does not request them |

Important: the real phase is **replay-critical**, not merely a harmless extra.
The official guide specifically recommends round-tripping it in agentic
multi-round histories. Initial hotfix tests cover both enums, final-only
appearance, invalid phase type/value, conflicting phase and exact second
request replay.

## OpenAI Chat Completions

References: [streaming chunk schema](https://developers.openai.com/api/reference/resources/chat/subresources/completions/streaming-events/),
[create and complete response](https://developers.openai.com/api/reference/resources/chat/subresources/completions/methods/create).

| Family | Wire fields and combinations | Required disposition |
|---|---|---|
| Root/chunk | id, object, created, model, choices, usage, optional service tier, system fingerprint, obfuscation | Identity/usage; envelope metadata not semantic |
| Choices | index 0 when n=1; delta or complete message; finish_reason; nullable choice logprobs; empty choices on usage-only final chunk | Support singular configured choice and trailing usage; reject unexpected multi-choice instead of choosing silently |
| Delta/message | role assistant, content string/null, refusal string/null, tool_calls; provider extension reasoning_content; optional audio/function_call | Content and reasoning typed; refusal is documented but nonempty native refusal currently rejected; portable captures it in replay without visible-text semantics, requiring explicit contract decision |
| Tool call | array of indexed deltas, optional id/type/function name/arguments, finish_reason tool_calls; nonstream full call | Accumulate fragmented args, validate exact JSON and stable identity; deprecated function_call shape separately unsupported |
| Terminals | stop, length, tool_calls, content_filter, deprecated function_call; stream usage after finish; [DONE] | Existing common branch covers first four; deprecated branch must stay explicit unless separately implemented |
| Other features | audio response, multi-choice, legacy function_call, predicted output/logprobs beyond current request capabilities | Explicit request/response disposition; do not accept audio as text or implicitly invoke it |

## Anthropic Messages

References: [Messages resource](https://platform.claude.com/docs/en/api/messages/create),
[streaming](https://platform.claude.com/docs/en/build-with-claude/streaming).

| Family | Wire fields and combinations | Required disposition |
|---|---|---|
| Root | message id, type, role, model, content, stop_reason/stop_sequence/stop_details, usage; optional container/service metadata | Identity/accounting (cache creation/read included), structured stopping evidence; stop_details nonempty must not be treated as unknown syntax |
| Stream | message_start, indexed content_block_start/delta/stop, message_delta, message_stop; ping/error may interleave | Validate block type and ordering; ping nonsemantic, error terminal; new event types handled safely, not tool execution |
| Text | text block, optional citations array; text_delta and citations_delta | Text and citations have different semantics. Native currently rejects nonempty citations and citations_delta; portable preserves typed citation payload. Required audit |
| Thinking | thinking text, signature; thinking_delta/signature_delta; redacted_thinking data | Preserve opaque signatures and redacted evidence; no invented replay signature |
| Client tools | tool_use id/name/input, input_json_delta plus matching block stop | Only committed typed tool calls; native DeepSeek hook is separate model extension |
| Stop reasons | end_turn, stop_sequence, tool_use, max_tokens, refusal, pause_turn, model_context_window_exceeded | First four supported; refusal must be distinct filtered outcome. Pause and context-window exhaustion need explicit behavior; cannot be silently mapped to success or an output-limit retry |
| Other union branches | server_tool_use/server results, hosted search/fetch/execution, other configured beta blocks | Not executable by default, separate capability contracts |

## Google Gemini Interactions

References: [Interactions API reference](https://ai.google.dev/api/interactions),
[streaming contract and examples](https://ai.google.dev/gemini-api/docs/streaming).
Pin the endpoint's version/API-revision; stable and beta are not interchangeable.

| Family | Wire fields and combinations | Required disposition |
|---|---|---|
| Root interaction | id, model, status, steps on nonstream, usage, optional parent, event_id/continuation token, timestamps | Identity/usage; explicit continuation authority, never resume an ambiguous write |
| interaction.created/completed | nested interaction object; completed stream may omit steps | Observe start/terminal and retained steps, no fabricated completion |
| interaction.status_update | **flat interaction_id and status**; optional usage/event_id/token; legacy nested extension also observed | **Fixed**: admit documented flat shape, reject mismatched identity, unsupported status and ambiguous two-form event. Do not treat progress as completion |
| Steps | step.start(index, step), step.delta(index, typed delta), step.stop(index, optional usage) | Match step kind/index and maintain generated lifecycle |
| Model output | text content with text delta; optional signature; other modalities image/audio | Text current profile; preserve signature; declare multimodal output support separately |
| Thought | thought_signature string, thought_summary content object | Opaque signature, optional summary, retained replay |
| Function | function_call, id/name/arguments/signature, arguments_delta string; completed interaction requires_action after tool | Validate/commit and preserve exact arguments/signatures, followup through typed tool result |
| Status enums | in_progress, requires_action, completed, failed, cancelled, incomplete, requires_continuation | Status update advisory only; explicit terminal and continuation behavior. Current terminal supports completed/incomplete/requires_action; other terminal variants need typed outcome audit |
| Other step/delta unions | hosted search/code, images/audio/documents and agent-specific events | Separate capability; current text-only direct tool profile must not request or silently execute unsupported branches |

## Release gate state

- [x] Official reference/date and current-profile union inventory for four shapes.
- [x] Responses phase original failure reproduced, strict positive/negative and
  replay differential tests pass.
- [x] Gemini flat status_update documented-example tests after patch.
- [x] Responses refusal, negative mixed-discriminant, and nonempty text metadata
  round-trip tests; exact native/Python replay and follow-up request.
- [ ] Complete the response text/refusal, annotation/citation, stopping and
  provider evidence dispositions noted above against real request capabilities.
- [ ] Expand generated contract corpus across every supported variant, including
  optional null/omitted and negative combinations, scalar/SIMD fragmentation.
- [ ] Separate configured endpoint loopback wiring from approved real provider
  smoke; no claim of comprehensive protocol coverage until that gate passes.

Do not mark the last entries complete based solely on the existing successful
22-route matrix. Update this inventory as the individual contracts are closed.

First repair verification: 272 focused Responses/subscription/strict/runtime
regressions on the phase fix, 56 failure feedback regressions, 22/22 route
loopback and 49/49 CTest; 107 combined item, Gemini evidence and failure
flow tests on the expanded two-image revision. The 9 phase and documented
Gemini update cases include negative identity/type/status contradictions.
No new state topology: existing response block text transitions and Gemini
progress transition retain their modeled semantics. This is not the final
all-provider compatibility gate.

Known-defect mitigation deployed 03:01 UTC from human-format release
`81aae96bf8a85348cf57970072f4808b4e48dddd` (development
`9198192f`). Exactly the Responses and Gemini image binaries changed;
resident host ABI remained 77. Rebuilt scalar/SIMD shape-validation driver
passed, CTest 49/49 and configured loopback matrix 22/22 passed on these
two images. Normal systemd restart while resident and sidecar were idle;
new resident and native_semantic_v3 Manager are healthy. Existing
configuration bytes and authenticated Memory module snapshot identical.
No real provider request was issued as part of this mitigation.
This is a narrow repair release, not completion of the audit.

## Mechanical official inventory and SDK oracle (active audit)

Do not maintain a hand-written list as the primary official inventory.
`scripts/snapshot_native_shape_protocols.py` extracts structural schema
graphs from the official OpenAI OpenAPI 3.1 spec (revision
`15f98ccabc989163484c69a5bd67b3bd5f7c1d28`), Anthropic's generated standard
and beta SDK types (revision `002aeffc6647e6980d34c7107f71862017fd30ff`),
and the official Gemini Interactions v1beta OpenAPI document (the deployed
Gemini routes currently use v1beta). Source hashes, full reachable
request/response fields, required/nullable alternatives, references and
unions are recorded in `spec/llm/protocols/official_shape_snapshot.json`.
Current extracted graph: OpenAI 426 components, Anthropic 762 type
declarations, Gemini 149 components. The generator is offline and AST-only
for the Anthropic SDK, with unresolved local references rejected.

`scripts/generate_native_shape_vocabulary.py` generates 342 official names
across 30 response families, including exact event/item/delta discriminants
and branch field/required lists, in
`spec/llm/protocols/official_response_vocabulary.json` and the native
`official_wire_vocabulary.inc`. Its compile-time verification instantiates
every family in the native shape driver. Vocabulary recognition is not
semantic admission: known out-of-profile hosted tool or unsupported
terminal names are distinguishable from unknown syntax, and cannot acquire
tool authority. The existing finite semantic admission tables remain
explicit and are being reconciled against these generated languages.
The official Gemini status enum additionally exposed `budget_exceeded`,
which is now recognized in advisory status updates without implying
terminal success.

SDK test data is now a second independent evidence source.
`scripts/import_native_sdk_fixtures.py` imports immutable public Apache-2.0
fixtures and records source test names, digests and exact SDK revisions
(OpenAI `8c82e58f1f0e79b8b30c493a26ce7434f2f6b596`,
Anthropic `002aeffc6647e6980d34c7107f71862017fd30ff`, Google
`d4c3c9efa278a0022392baf8386b0a0e4dec5125`).
`scripts/snapshot_native_sdk_oracles.py` actually ran the pinned OpenAI
3.64.0 and Anthropic 2.17.0 accumulators on 32 raw wire recordings, using
private offline test dependencies; no production SDK path or credentials.
The resulting oracle and fixtures are checked into
`tests/fixtures/native_shape_sdk`. Native tests compare parts, exact
replay, tool identity and arguments, accounting and terminal metadata.
The only Completion replay normalizations are the SDK's stream-only
tool index and synthetic absent-field null defaults.

The SDK corpus exposed and the native decoder now handles Completion
refusal (visible text, exact refusal replay, no tool authority),
Anthropic direct caller metadata, citations and citation deltas,
container/stop details, empty filtered refusal, and max-token truncation
of an open tool JSON draft. The latter uses a generated Jacquard Abandon
transition: only max_tokens and an open tool draft may abandon; no tool
commit or fabricated arguments. SemanticDraft permits an honest empty
content-filter terminal. Actual TLC: both updated safety models and the
generated block topology passed; four new/updated relevant mutants
produced their required counterexamples. The official unknown-event
fixture includes an out-of-order orphan block-stop; the native profile
rejects the invalid order but an independently tested variant retaining
all eligible unknown advisory events succeeds with bounded counted
metadata and no invented accounting. Hosted tools, beta fallback/
compaction and unrequested multi-choice still remain explicit refusals;
malformed JSON is not an accepted call. The 34-case native differential
suite and exception-disabled shape driver passed.

Remain open: direct upstream Responses helper/WS test corpus and
Gemini official SSE examples/SDK typed-event comparisons; the complete
field/union disposition and ordinary-profile gaps, actual local full CI,
formal checks for later topology changes and approved provider smoke.
This stage has not been deployed.

### Responses and Gemini second differential milestone

The original twenty Responses SDK commentary fixtures (including terminal
output omitted/null/empty and mixed message/tool phases) are preserved
as exact test input. The pinned mocks use a completed status for the
initial created event; that is not legal wire order, and is refused.
A separately labeled derived fixture changes solely the initial status
to in_progress. Coherent derived histories now match the upstream SDK
response accumulator and exact replay. Contradictory terminal output
and unknown phases remain refusals. An item-done can close an otherwise
open block only after exact proof of the final text and metadata.

The six documented Gemini SSE excerpts are recorded with their original
wire shapes and synthetic text. They are checked through the pinned
Google GenAI 3.7.0 SDK event type adapter; the complete text/thought
example is reconstructed and compared against native ordered replay.
Other excerpts do not establish complete ordinary-client semantic runs.
The eight upstream Responses WebSocket sequences also exercise all
three native lexer scan modes; unsupported or incoherent semantic
sequences are not counted as successes.

Responses supports documented queued advisories, separate raw reasoning
and summary lanes, annotation-added/nullable annotation placeholders,
and direct synchronous caller metadata. Non-direct or asynchronous
calls do not acquire tool invocation authority. Incomplete reasons
are distinguished: explicit max_output_tokens alone enables length
recovery; content_filter is a filtered finish; max_messages, steered
and absent reason are provider failures rather than inferred retries.
Gemini text annotations are retained and checked against the terminal
replay; budget_exceeded, cancelled, failed and requires_continuation
remain typed provider failures, with no invented successful length
receipt. Generated vocabulary now covers 403 names across 36 families.
The exception-disabled shape driver and 150 offline differential and
negative-combination tests passed locally. These additions have not
been activated in the resident Pal process.

The direct-profile disposition ledger now enumerates all 403 names and
945 variant-field tuples in the 36 reviewed finite families, including
requiredness. The audit fails if a name, field tuple, or requiredness
changes without explicit review. It distinguishes semantic authority,
retained metadata, ignored request/diagnostic echoes, direct provider
failures, advisory events, and non-enabled profile or beta inventory.
It does not claim recursive validation of every opaque diagnostic or
request echo against all 1,337 declarations.

Responses output-text delta/done log probabilities are now retained
and validated against terminal replay, with the documented distinction
between event log-probability records and terminal token bytes. Messages
stop_sequence is a nullable string, not an array, and repeated or
contradictory stop metadata is rejected. Documented context-window and
pause-turn stops produce provider failures rather than invented
successful retries. The exception-disabled shape driver and 161
offline differential/negative tests passed. Regeneration checks
against all pinned official source inputs and the independent SDK
oracles passed. The complete native generated-model registry,
including actual TLC and its expected mutant counterexamples, ran
successfully (not only inventory). Full release build/regression is
still a separate gate.

### Release validation (2026-12-05 UTC)

Development source `da7173f15e6dda2c805826b6e7638136c9691fbb`
was rendered into the formatting-only human release
`27efad4d7b515608972bec8042d60fe53ef179f4`.
The complete exception-disabled build succeeded in both representations.
The final four Python CI batches used the human release native extension
on the import path: 10,909 passed, 204 skipped, zero failures.
Native CTest was 49/49; the independent offline SDK/official examples
and negative-combination suite was 161/161. All 22 configured endpoint
rows passed the loopback-only native protocol matrix. Mypy passed
102 sources, the repository formal inventory passed, and actual native
TLC checked 70 models plus 225 expected mutant counterexamples.
The pinned source/SDK regeneration and disposition checks passed.

The release archive and all native shared objects were checksummed,
activated only with zero active turns and zero queued messages, and
the new resident process confirmed the staged ABI 77 library mapping
and a functioning local control/status surface. No live provider
attempts were made in this verification; an independent real provider
smoke still requires permission to submit requests. Consequently the
evidence establishes official direct-client protocol coverage and
offline behavior, not exhaustive interoperability with arbitrary
gateway extensions, hosted tools, beta-only capabilities or all
possible live provider responses.

### Live service-tier resolution follow-up

A complete 27-frame Responses capture on the deployed release showed
a stable response generation and model but service_tier resolving
from auto at creation/in-progress to default at completion. The official
Responses API defines the response tier as effective processing mode,
which can differ from the requested mode. Tier is therefore typed
reporting evidence, not immutable semantic identity. The common draft
retains the last nonempty tier while generation, model and provider
route still reject changes, with field-specific diagnostics. No
state-machine topology changes. The actual capture was replayed
privately offline before and after the fix; the new decoder completed
with exact terminal output and effective tier. The checked-in
regression is synthetic and contains no user/provider capture content.
No original request was retransmitted.

### Cross-shape reporting-field audit

The official Chat Completions stream permits a final usage-only chunk;
the actual tier can be resolved there even after a choice has finished.
The Gemini reference similarly puts final usage and effective tier in
the interaction-completed receipt. Added positive and negative cases
for both, preserving stable generation/model/provider checks. The
official Anthropic SDK fixtures exposed an accounting/diagnostic gap:
the actual tier is reported as Message.usage.service_tier and was not
read by the native or portable reporting layer. It now takes precedence
over root-level gateway echoes and survives later partial counters.
The direct-profile vocabulary includes the official standard Message
usage and message-delta usage field families and the tier enum. No
state topology changed; reporting fields remain non-authoritative.

### Snapshot/fragment lifecycle audit across all four shapes

The pinned OpenAI and Anthropic SDK accumulator implementations, not
only Pal's old portable decoders, exposed additional receipt rules.
Completion strings are deltas: an identical fragment of a tool name is
not a duplicate to discard. The standard shape now appends it exactly.
Anthropic thinking signatures are opaque complete receipts: the SDK
assigns signature_delta, and official guidance sends one before block
close. Non-empty initial text/thinking content is also present in the
block schema and is accumulated by the SDK. The native and portable
parsers follow those rules; the old synthetic split-signature fixture
was corrected to a single actual signature receipt.

Responses final function argument receipts may differ in serialization
but must agree as valid parsed JSON; semantic differences still refuse.
The pinned SDK also admits a terminal completed snapshot without a
separate final output_item.done. Native admission is narrower: the
entire last item must be proven by observed content and stable identity,
and any tool arguments must already be present and parse to the same
object. Existing generated CloseBlock/CloseItem transitions are reused;
no provisional commitments are published if terminal settlement fails.
Missing terminal output, changed content or arguments, and invented
tool arguments are still rejected.

Gemini optional thought_summary.content, thought_signature.signature,
arguments_delta.arguments and text_annotation_delta.annotations can
be absent in their official union; a missing optional value is a no-op
only on its valid active step. Missing required text, wrong lanes and
explicit null payloads are rejected. The exact pinned SDKs were run
offline on six explicitly labeled derived receipt edge cases (not
claimed as raw provider recordings), with native positive and negative
comparisons. The shape driver and 193 boundary tests passed; actual
TLC for ResponsesItemSafety, AnthropicBlockSafety, InteractionStepSafety,
and SemanticDraftSafety passed. No topology was changed.

### Terminal receipt and truncation audit

OpenAI's reasoning guide explicitly permits max_output_tokens to end
a response before visible output. Every shape now routes a proven empty
length receipt through the existing SemanticDraft SealEmpty guard,
preserving usage and explicit finish without inventing assistant text or
an empty outbound replay. The application still refuses empty ordinary
successful assistant turns; this is separate from provider wire syntax.

A Responses function item explicitly marked incomplete is never a
semantic call or commitment, even if its partial arguments happen to
parse as an object. Its raw item is withheld in source_payload and
removed from effective replay. A matching incomplete terminal may
close the last raw item without granting authority. Completed terminal
with incomplete items, mismatched partial evidence, or unproven tool
arguments still fails. This rule is also modeled in ResponsesItemSafety:
withheld and authorized item identities are disjoint, and a withheld item
cannot settle as ordinary success. Both corresponding mutants are checked.

Messages max_tokens may end before the last tool is complete. The
streaming abandonment path now preserves the original partial argument
bytes in source evidence; non-stream last tool items have no separate
closure receipt, so max_tokens withholds that last call conservatively.
Previously closed tools retain their original commitment evidence.
The Responses decoder also records terminal accounting before checking
semantic status/output/identity, including non-stream failure paths,
without adopting a contradictory generation identity. No request was
retransmitted during these offline checks.

## Independent provider fixture corpus

The official Python SDK corpus is supplemented by independent public
test recordings, pinned by exact source revision and SHA-256:

- Vercel AI SDK, `768cd3ac4d4940cfe989a32d48dd3701d2ab835e`:
  26 JSONL event recordings, spanning all four supported shapes. The
  upstream `.chunks.txt` files are event objects, not original HTTP
  byte streams; they are imported unchanged and framed offline.
- Anthropic TypeScript SDK, `e63850c48d2718df49897f5767f754b91d3d45c2`:
  three complete SSE fixture files, including one partial tool argument
  interrupted by max_tokens. These are byte-distinct from the Python
  SDK recordings.
- OpenAI TypeScript SDK, `83efc42218d891a37c36c52558241ea6a6bc3306`:
  reviewed sparse Responses and final-phase accumulator test cases.
- Google JS GenAI SDK, `4bfaaacefc552d7f02a6c46df597d2ca03a58e61`:
  reviewed interaction lifecycle and continuation tests, including
  absence of a server interaction ID on store=false streams.

The first two sources form the imported Apache-2.0 corpus at
`tests/fixtures/native_shape_independent/`. The other two are reviewed
corroboration, not additional imported or executed tests. Source
licenses and hashes accompany the files. The encrypted Responses
recording contains four generations; each is replayed independently,
yielding 32 generation cases from 29 fixture files. A malformed JSONL
parallel-tool wrapper was not imported. Provider-hosted execution and
unrelated provider profiles are outside this direct client corpus.

`scripts/import_independent_shape_fixtures.py --source-root ... --check`
verifies the exact external data. The separate
`scripts/snapshot_independent_shape_oracles.py --check` reproduces
checked-in semantic outcomes with pinned official offline Python SDKs
(OpenAI 3.64.0, Anthropic 2.17.0, Google 3.7.0).
The Google SDK exposes typed events rather than an accumulated step
list; the independent reference reconstructs that list from those typed
events. No upstream application code, provider request, or client tool
is executed. CI compares native effective replay, visible output and
applicable usage with this reference, and checks scalar, scalar-batch
and automatic DFA parity.

Two verified discrepancies were corrected:

- Responses encrypted reasoning is an opaque receipt. In the upstream
  trace it changes from item-added to item-done and again at terminal,
  while item identity and semantic summary are stable. Keep the final
  typed nonempty ciphertext; do not allow a later omission or empty
  string to discard already observed nonempty evidence. Item identity,
  summary and content remain exact.
- Gemini flat status updates may carry an empty interaction_id in
  store=false recordings. The DFA admits that typed string; the semantic
  guard accepts it only for an explicit stateless request with no parent
  or established generation ID. Nonempty foreign identities remain
  contradictions.

Of 32 generation cases, 29 settle and three deliberately refuse:
the provider error fixture (typed provider failure), a Copilot gateway
generation-ID rotation (not a direct OpenAI profile), and a Responses
phase fixture with omitted intermediate deltas (its final text
contradicts the accumulated prefix). The latter includes sequence
gaps and cannot establish complete replay. One Azure model-router
fixture settles natively but is refused by the strict SDK accumulator;
its direct text, finish and usage are checked against its event data
instead of claiming SDK semantic agreement.
