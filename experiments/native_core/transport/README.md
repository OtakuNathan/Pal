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

## Immutable fixed-length upload source

The native Request can carry either its original contiguous body or a
`ChunkBody` containing resident-sealed immutable byte references. No caller
can manufacture an external image's shared-pointer deleter for these refs:
use `Pool::seal_upload_chunk` in the storage/transport owner. The transfer
takes its own pins and owns the checked length and forward-only read cursor.
libcurl's read callback copies no more than its offered buffer; the cursor
releases only consumed transfer refs. Repeated history-owned chunks remain
valid for later requests. Early cancellation or physical completion detaches
the easy handle and discards unread refs. Upload length overflow, unsealed
chunks, simultaneous flat/chunk bodies and caller-supplied conflicting HTTP
framing headers fail before admission. Rewind after consumption is refused
rather than silently replayed.

This is generic byte IO, with no model, cache, or history policy. Consumed
means copied into libcurl, not sent to the peer or accepted by a provider;
submission extent and joined terminal observations retain their existing
meaning. TLS and socket ownership stay exclusively with libcurl/OpenSSL.
Existing Python bridges and cold shape encoders still supply contiguous
bodies. The isolated native L/R shape projector now supplies reused sealed
chunks, including nested seam content; see [model projection](../model/README.md).
This transport primitive does not implement L/R installation, infer a
provider prefix ID, or claim whole-Pal memory/CPU savings.

## Build

Supply the existing pinned FF/Jacquard/Portal source roots. Jacquard is now
required for the HTTP/WebSocket transport target itself (not only resident
integration drivers), because the connection phase is generated. This opt-in target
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
  native_http_resident_driver native_http_bridge_driver \
  native_ws_phase_driver native_ws_port_driver native_ws_bridge_driver -j1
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
renewal can use the same generic port. The separately opt-in Responses
WebSocket port is described below. All sidecar RPC contracts are unchanged.

## Gate status

HTTP/SSE and WebSocket are implemented as opt-in compatibility slices,
**not a default native provider replacement**.
The 13-case offline observable baseline now matches; see [REPORT](../REPORT.md)
for its scope, regressions and transport-only measurements. Provider parity
(including upgrade body fidelity, live API compatibility, SDK removal across
all LLM failure/credential paths), dynamic C++ codecs, native IR/projection/Execution,
and mapped persistence are separate gates. In particular the candidate's
`timeout_ms` is a whole-exchange deadline rather than the SDK's per-operation
or inter-frame read timeout, and an ordinary HTTP response-head receipt is
not proof of the exact instant of wire submission. These distinctions need
provider/lifecycle tests before selecting this path by default. The prior
Rust pilot remains historical evidence, not a dependency of this module.
No online runtime has been activated or changed.

## WebSocket continuation

The same optional libcurl build includes a generic RFC 6455 connection lane
(`pal_native/websocket.hpp`, `websocket_awaitable.hpp`). `Open`, `Send`, `Receive`
and `Probe` are typed, one-at-a-time owner-loop operations. libcurl owns the
actual upgrade and framing (`CURLOPT_CONNECT_ONLY=2`); the easy handle stays
attached to its multi handle until physical detachment. The native loop has
one bounded complete-message prefetch and an incremental fragmented-message
buffer. It handles ping/pong and peer close while idle; it never decodes
provider JSON. Send/receive have separate deadlines. Closing tries a single
nonblocking close frame then joins local detachment, without claiming a peer
acknowledgement. Staged worker handles can be cancelled before connecting;
FF awaitables receive exactly one operation result. No new I/O thread.

`PAL_NATIVE_WS_PILOT=1` explicitly selects the native WebSocket route on a
compatible native wheel (`WS_ENABLED`). The existing Responses owner keeps
endpoint/model/credential isolation, submission and retry policy, continuation
and terminal recognition, and the FdLease fence. It uses a generic connection
protocol; the legacy WebSocket client remains injectable and lazily imported.
When the HTTP pilot is also selected, the existing authorized TLS auxiliary
input-token count uses the generic bound HTTP port, not an SDK client.
Upgrade refusals preserve HTTP status and headers. libcurl may not deliver the
rejection body; incomplete bodies are explicitly marked (no invented quota
or authentication detail, no second request to recover a missing body).
Provider-specific upgrade error fidelity is therefore still an activation
gate. Both pilots remain off by default.


## Generated WebSocket connection phase

`websocket_phase.inc` is the single phase topology for the real Connection
owner. Jacquard's generated machine owns Fresh, Upgrading, Open, detached
Closed and permanently admission-closed Stopping. No handwritten assignment
changes the phase; the old separate stopping boolean is gone. The only
Upgrading-to-Open event carries typed evidence (Curl success, HTTP 101,
active socket, attached easy handle). The rulebook guard checks every
field. All Curl/libuv/receiver effects occur outside dispatch; the complete
Detach/Stop relation is checked at compile time. Closed cannot begin a new
upgrade, and Stopping cannot regain admission. Repeat Stop is a rejected
idempotent request, not a second cleanup or completion.

The pure phase driver builds with exceptions disabled and enumerates the
five states, Begin/Detach/Stop and all sixteen handshake evidence
combinations, plus a delayed successful receipt after Stop. Real
FF/libuv loopback tests exercise pre-upgrade cancellation, duplicate
Open, rejection/peer-close terminal behavior, busy and permanently closed
admission and successful reuse of the still-open socket.

```sh
python experiments/native_core/spec/check_websocket_phase.py \
  --jacquard <pinned-jacquard-source-root> --jar <approved-tla2tools.jar> \
  --output /tmp/pal-ws-formal
PAL_NATIVE_WS_PHASE_DRIVER="$PWD/build/native-http/native_ws_phase_driver" \
PAL_NATIVE_WS_DRIVER="$PWD/build/native-http/native_ws_port_driver" \
PAL_NATIVE_WS_BRIDGE_DRIVER="$PWD/build/native-http/native_ws_bridge_driver" \
  python -m pytest -q tests/isolated_demo/developer/test_native_websocket_port.py
```

The formal check compares the committed emitter output with the DSL, runs
the generated phase safety model and a history-flag lifecycle model, and
requires counterexamples from generated early-upgrade, closed-reopen and
stopped-admission-reopen mutants. TLA+ verifies the accepted event ordering, not actual Curl return
codes or arbitrary runtime guards. This is the connection/admission phase,
not yet a formal proof of all operation slot/receiver/callback and physical
libuv handle lifecycle, nor an exception-free transport build.
