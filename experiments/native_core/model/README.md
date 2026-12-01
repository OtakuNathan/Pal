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

The two converter images implement **bounded ordinary text**, both JSON and
SSE, for OpenAI Completion and Anthropic Messages. Each streaming decoder is
owned by one invocation, not the module or core. It captures ordered text
deltas, Anthropic block commits, normalized partial usage and native replay.
Same-endpoint/model/shape text replay is verified against semantic text before
reuse; unsupported or foreign replay is refused before I/O. A streaming
request may receive a successful complete JSON response instead of SSE.

The shared backend interprets neither provider's SSE event names nor JSON
schema. A decoder's semantic terminal is a candidate until the lower
request's physical terminal has joined: it closes the remaining transport
tail, waits for the joined receipt, and only then emits the semantic outcome.
An explicit cancellation before that receipt discards the candidate; an
already observed lower transport failure still wins. Shape decoders reject
malformed or unsupported semantic events, and a missing finish cannot turn
into a completed response. Completion supports clean EOF after a known finish;
Messages requires a valid message_stop following its closed blocks and finish
evidence. These are deliberately bounded pilot rules, not a claim of parity
with every compatibility provider.

The observation variant adds a typed ItemCommitted receipt (ABI 2).
Module ABI 3 also includes the generic immutable upload source; old module
layouts are rejected before construction. Count and Compact remain
typed unsupported, as do tool and reasoning parts, advanced policies, opaque
replay extensions and unimplemented model-specific behaviors. None silently
falls back or becomes a weaker request. The production Python codecs remain
the owner of unmigrated semantics, and the resident is not switched to this
candidate. Future modules implement their own backend/converter and reuse the
core transport without a new service method per shape.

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
  native_model_service_driver pal_model_openai_completion \
  pal_model_anthropic_messages -j1
PAL_NATIVE_IR_DRIVER="$PWD/build/native-model/native_ir_driver" \
PAL_NATIVE_MODEL_BUILD="$PWD/build/native-model" \
python -m pytest -q tests/isolated_demo/developer/test_native_prompt_ir.py \
  tests/isolated_demo/developer/test_native_model_service.py
```

This is an isolated FF/libuv owner-loop driver using the actual generic HTTP
port and loaded `.so` images. It is not yet mounted as a business authority in
`NativeCoreHost`, and the native wheel does not enable this service. The
production binding, native prompt history/projection and full converter/model
policy parity are separate migration gates. The transport pilots remain
explicitly opt-in with an unchanged legacy rollback path.
