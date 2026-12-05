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
