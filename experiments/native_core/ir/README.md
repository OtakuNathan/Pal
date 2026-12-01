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
format. Depth, byte and node bounds are explicit. Python remains the current
history authority; no existing runtime history is converted automatically.

`NativeValues` seals typed native values and creates the immutable owning
`Ref<T>` in the common IR library. The constructor accepting a shared control
block is private: shape images cannot accidentally export a deleter located
in a `.so` that may be unloaded. A ResponseRef remains usable in native
history after its supplying shape module retires. The request takes a sealed
message batch without copying it across invocations. A reserve hint is capped
and means expected *messages*, not a context window token/byte guarantee.

See the [model service boundary](../model/README.md) for the first consumers
of these values. Actual L1/history ownership, incremental L/R projection,
all provider codec semantics and integration with the production Resident
remain subsequent steps. Do not claim a whole-Pal memory saving from an
isolated typed value roundtrip.
