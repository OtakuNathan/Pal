# Common native model service and external shape images

The one schema is `include/pal_native/model_service.def`; `model_import.inc`
is a projection adapter for Portal's import generator, not a second set of
method declarations. Every shape uses the same typed Generate, Next, Cancel,
Close, Compact and Count methods. A new shape supplies a Portal backend and
its IR converter, plus bound endpoint/model configuration. The resident
never dispatches a model name or shape through a central switch.

`ServiceAdapter<Backend>` is the thin native module ABI projection. It uses
Portal's generated `bind_erased_async` view and `invocation<R>`; the host's
`BoundInvocation<R>` adds only the admission/lifetime guard, and FF consumes
it through Portal's existing concrete invocation adapter. There is one
Portal erasure, not a second erased invocation with another operation state. The request and result
remain typed C++ values. There is no Portal RPC wire-frame encode/decode in
this same-process calls path. The external JSON converter is instantiated
only in its shape image; native IO is borrowed through the generic owner
ports. The current modules use `HttpIo`, not an independent executor or a
provider SDK. WebSocket is another generic owner interface in the contract.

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
borrowed. The current single-owner registry does not yet use Lease access
handles for mutable history. No dynamic compilation of user text, automatic
module discovery, untrusted code loading or live endpoint activation occurs.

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
Portal operation state exists. ABI 4 adds the call identity on the item
receipt and the redacted-reasoning delta flag.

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
and Interactions require a semantic terminal and matching closed item/step
content and identity, including arguments and reasoning evidence. Gemini
preserves an empty length receipt without inventing text. A provider failure
carried inside successful HTTP status is distinct from a schema/protocol
failure. These intentionally bounded policies do not imply support for
arbitrary compatibility-provider extensions or malformed-argument recovery.

Responses, Messages, and Interactions implement native Count for supported
text, tool definition/result and tool-call histories. A trusted endpoint
binding explicitly enables count_input after its capability policy selects
the provider counter. Configuration is validated and compiled to a typed
policy once at binding time. Invalid options refuse publication; missing or
disabled capability refuses Count. Completion has no native Count.
Interactions refuses unprojectable steps (including thought steps and
interaction-only text identities) instead of dropping them to produce a
smaller count. Count has a whole-request timeout and joins the lower HTTP
terminal; production turn cancellation/auxiliary binding remains a separate
gate.

Compact, multimodal/artifact parts, subscription-specific and server-side
continuation policies, model-specific hooks, transformed reasoning windows,
request-scoped instruction/cache policies, and their complete recovery
semantics remain explicit migration gates. None silently falls back or
becomes a weaker request. Native service mounting and production L1 history
authority remain separate; existing Python codecs continue to own those
production behaviors.

## Private build

```sh
cmake -S experiments/native_core -B build/native-model \
  -DPAL_NATIVE_BUILD_APP=OFF -DPAL_NATIVE_BUILD_TESTS=ON \
  -DPAL_NATIVE_BUILD_IR=ON -DPAL_NATIVE_BUILD_HTTP=ON \
  -DPAL_NATIVE_FF_INCLUDE_DIR=<ff> \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<jacquard-include> \
  -DPAL_NATIVE_PORTAL_INCLUDE_DIR=<portal> \
  -Dnlohmann_json_DIR=<json-cmake-package>
cmake --build build/native-model --target native_ir_driver \
  native_model_service_driver native_model_count_driver native_model_tool_driver \
  pal_model_openai_completion \
  pal_model_anthropic_messages pal_model_openai_response \
  pal_model_gemini_interactions -j1
PAL_NATIVE_IR_DRIVER="$PWD/build/native-model/native_ir_driver" \
PAL_NATIVE_MODEL_BUILD="$PWD/build/native-model" \
python -m pytest -q tests/isolated_demo/developer/test_native_prompt_ir.py \
  tests/isolated_demo/developer/test_native_model_service.py \
  tests/isolated_demo/developer/test_native_item_model_service.py \
  tests/isolated_demo/developer/test_native_model_count.py \
  tests/isolated_demo/developer/test_native_tool_model_service.py
```

This is an isolated FF/libuv owner-loop driver using the actual generic HTTP
port and loaded `.so` images. It is not yet mounted as a business authority in
`NativeCoreHost`, and the native wheel does not enable this service. The
production binding, native prompt history/projection and full converter/model
policy parity are separate migration gates. The transport pilots remain
explicitly opt-in with an unchanged legacy rollback path.
