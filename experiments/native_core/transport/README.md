# Native HTTP port (phase 1, explicit candidate)

The resident owns one FF/libuv loop. The transport is a provider-neutral
libcurl multi-socket service attached by the borrowed `LoopService` contract;
it does not create a scheduler or a provider decoder.

* `pal_native/http.hpp`: typed Request, Head/Chunk/SSE/Activity and terminal
  observation; explicit bounded connection-pool owner.
* `pal_native/http_awaitable.hpp`: FF pooled, one-shot next-observation
  awaitable. Cancel the request through its pool; do not resume the awaitable
  separately. Callbacks never execute a continuation on libcurl's stack.
* `http_bridge.hpp`: bounded compatibility-worker admission and joined
  cancellation on the same native loop. Admission is not wire submission;
  the first pull occurs only after the caller binds its cancellation capability.
* `pal.foundation.http_contracts` / `native_http`: typed compatibility port
  via Portal. Blocking next/close release the GIL; the native reducer never
  enters Python. The temporary hex/JSON envelope only marshals generic fields.
* `pal.llm.native_http_codec`: bound upper endpoint strategies, selected once;
  URL, auth, operation, terminal marker and continuation policies belong here,
  not to the transport.

TLS uses libcurl's OpenSSL backend with peer/name verification enabled.
Asynchronous DNS is required. Direct versus environment-proxy behavior and an
optional CA bundle are generic pool options; no redirect or provider retry is
implemented in the lower port. HTTP status is not interpreted as a failure.
A bounded raw chunk and incremental SSE parse provide backpressure without
collecting the entire stream. A malformed UTF-8 SSE line produces a transport
protocol error. An unfinished final SSE event is not dispatched.

## Build

Supply the existing pinned FF/Jacquard/Portal source roots. This opt-in target
requires libcurl >= 8.14 built with OpenSSL and asynchronous DNS, libuv, and
nlohmann/json >= 3.11 for the transitional Portal envelope. CMake never fetches
dependencies. On Debian the initial development host lacked the libcurl and
nlohmann development packages; verified matching Debian packages were
downloaded/extracted under the ignored build directory without installing
system packages.

```sh
cmake -S experiments/native_core -B build/native-http \
  -DPAL_NATIVE_BUILD_APP=OFF -DPAL_NATIVE_BUILD_HTTP=ON \
  -DPAL_NATIVE_BUILD_TESTS=ON \
  -DPAL_NATIVE_FF_INCLUDE_DIR=<ff> \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<jacquard-include>
cmake --build build/native-http --target native_http_port_driver \
  native_http_resident_driver native_http_bridge_driver -j2
PAL_NATIVE_HTTP_DRIVER="$PWD/build/native-http/native_http_port_driver" \
PAL_NATIVE_HTTP_RESIDENT_DRIVER="$PWD/build/native-http/native_http_resident_driver" \
PAL_NATIVE_HTTP_BRIDGE_DRIVER="$PWD/build/native-http/native_http_bridge_driver" \
python -m pytest -q tests/isolated_demo/developer/test_native_http_port.py
```

If supplied locally, set `PAL_NATIVE_CURL_INCLUDE_DIR`,
`PAL_NATIVE_CURL_LIBRARY`, and `nlohmann_json_DIR` (CMake) explicitly.
For an actual native wheel, additionally set `PAL_BUILD_NATIVE=1` and
`PAL_BUILD_NATIVE_HTTP=1` (the nlohmann package root override is
`PAL_NATIVE_NLOHMANN_JSON_DIR`).

Build the live module with both `PAL_NATIVE_BUILD_LIVE=ON` and
`PAL_NATIVE_BUILD_HTTP=ON` to run the Portal tests and
`tests/test_native_runtime_http.py` with `PAL_NATIVE_LIVE_DIR` set.

A private native runtime can explicitly select the ordinary native HTTP path
with `PAL_NATIVE_HTTP_PILOT=1`. The portable/default legacy path is unchanged.
Unsupported transport/profile combinations remain visibly on their existing
backend; a native-request failure never silently replays via an SDK. OAuth
renewal can use the same generic port. The Responses WebSocket path and all
sidecar RPC contracts still use their original transport.

## Gate status

This is the first implementation slice, **not the complete phase 1 or phase 2**.
The 13-case offline observable baseline now matches; see [REPORT](../REPORT.md)
for its scope, regressions and transport-only measurements. Provider parity
(including WebSocket, live API compatibility, SDK removal across all LLM
failure/credential paths), dynamic C++ codecs, native IR/projection/Execution,
and mapped persistence are separate gates. In particular the candidate's
`timeout_ms` is a whole-exchange deadline rather than the SDK's per-operation
or inter-frame read timeout, and an ordinary HTTP response-head receipt is
not proof of the exact instant of wire submission. These distinctions need
provider/lifecycle tests before selecting this path by default. The prior
Rust pilot remains historical evidence, not a dependency of this module.
No online runtime has been activated or changed.
