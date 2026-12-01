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

The two initial converter images implement **ordinary non-stream text**
OpenAI Completion and Anthropic Messages requests, using one common backend
implementation template. They explicitly reject unsupported features before
provider submission (streaming, tool features, native replay, nontrivial
model options, request-scoped policies, and advanced context). Count and
Compact return a typed unsupported result. The response decoder handles the
basic text envelope/usage. This is a first real native data-plane slice, not
provider-complete LLM behavior or a replacement for the production Python
shape codecs. Future modules implement their own backend/converter and can
reuse the core transport without changing this `.def`.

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
