# Standalone native LLM shape module

This is the wire-codec layer of the native model service, not another
resident, model router, or provider SDK. The production source and image ABI
are shared by the standalone build and the full native core:

- `*_event_parser.hpp`, `wire_dfa.hpp`: typed event parsing, including the
  scalar and automatic SIMD paths.
- `*_decoder.hpp`, `semantic_draft.hpp`: incremental semantic receipts and
  provider replay evidence.
- The four converter translation units: request IR to wire payload, stream
  and terminal receipt adapters, and the existing native image descriptor.
- The owner supplies transport ports; the standalone tests use a finite
  in-memory port, never a real transport or provider credential.

The optional `pal_model_closed_receipt_v1` descriptor exposes plain closed
input encoding for the checkpoint probes. It leaves the required
`pal_model_module_v1` descriptor unchanged. The image validates its narrow
input profile and returns message positions. The host supplies the sealed
storage and captures item boundaries. Replaying reasoning, authorizing a
target endpoint, committing a cut and authenticating a journal remain
outside this entry. A receipt cannot establish model compatibility.

Model-specific strategy/assembly, execution, channels, persistence and
resident lifecycle are outside this build profile. The images still use
the production IR, Portal, Lease, FF and Jacquard contracts. This is an
independent build/test boundary, not a new image ABI or a duplicate codec.

## Build without the Pal runtime

From the repository root, using the same verified local dependency source
roots as the normal native build (see [dependency pins](../../dependencies/README.md)):

```sh
cmake -S src -B build/native-shapes \
  -DCMAKE_BUILD_TYPE=Release \
  -DPAL_NATIVE_SHAPES_ONLY=ON \
  -DPAL_NATIVE_LEASE_INCLUDE_DIR=/path/to/lease \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=/path/to/jacquard/include \
  -DPAL_NATIVE_PORTAL_INCLUDE_DIR=/path/to/portal \
  -DPAL_NATIVE_FF_INCLUDE_DIR=/path/to/flux-foundry
cmake --build build/native-shapes --target pal_native_shape_tests -j4
ctest --test-dir build/native-shapes -L native-shape --output-on-failure
```

CMake 3.25+, GCC or Clang with C++20, nlohmann-json 3.11+ and OpenSSL Crypto
are required. The isolated profile enforces the exception-disabled
production image ABI. It configures no CPython development package,
libcurl/HTTP transport, libuv runtime, resident, assembly images, or demo.
Configuration/build never downloads dependencies.

`pal_native_shapes` builds only the four production SOs and their shared
IR library. An individual image can be built by targeting
`pal_model_openai_response`, `pal_model_openai_completion`,
`pal_model_anthropic_messages`, or `pal_model_gemini_interactions`.
`PAL_NATIVE_BUILD_TESTS=OFF` omits all test drivers.

## Test layers

1. `native_shape_validation_noexcept_test`: native DFA, typed decoder,
   semantic rejection, and projection validation. Build just the
   `native_shape_validation_noexcept_driver` target if only codec tests
   are needed.
2. `native_shape_image_<shape>`: load the actual built production image,
   check its ABI, feed a canonical IR request through Portal, inspect the
   exact encoded request in the in-memory owner port, replay a finite
   response, check the completed semantic IR and join/close the stream.
   Each of the four images has its own CTest case. No network socket,
   Python runtime, or model assembly is involved.
3. Optional offline differential corpus: configure again with
   `-DPAL_NATIVE_SHAPE_PYTEST_EXECUTABLE=/path/to/python-with-pytest`.
   This registers `native_shape_sdk_corpus` and, for exception-disabled images,
   `native_shape_image_corpus` under the same CTest label. The second suite
   feeds fixed offline streams through the built SO's ABI and verifies the
   joined response/refusal, streamed observations and close/quiescence against
   the independently tested source-level decoder. Its port is memory-only.
   It uses the checked-in pinned official SDK and independent fixture
   data, reference results, negative cases and scalar/batch/auto parity
   tests. Only pytest is needed, not an installed Pal or provider SDK;
   the regular runtime's test configuration is excluded. Regenerating
   SDK oracle snapshots is a separate explicitly pinned offline task.

To build and exercise just one image (without building the other three):

```sh
cmake --build build/native-shapes --target native_shape_image_offline_driver pal_model_openai_response -j4
ctest --test-dir build/native-shapes -R '^native_shape_image_openai_response$' --output-on-failure
```

The same CMake target declarations and tests are used by the full native
project. The standalone profile does not replace full transport,
composed endpoint, lifecycle or TLC acceptance when those contracts
change. The fixture provenance and explicit refusals are documented in
[the protocol audit](../../../docs/native_shape_protocol_audit.md).
