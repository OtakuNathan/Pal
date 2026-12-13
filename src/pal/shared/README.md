# shared

Owns:
- stable cross-module constants and ownership boundaries
- types that are semantically shared across multiple subsystems

Does not own:
- business logic
- persistence implementations
- runtime orchestration

Exposes:
- runtime-vs-durable ownership constants
- minimal cross-module stable contracts
- shared introspection call/result/port contracts
- the single provider-neutral Tool Protocol IR and tagged invocation result

`tool_protocol.py` owns tool definitions, calls, transcript results, execution
results, effect/retry outcomes, and recovery affordances. The `tool_call.py` leaf keeps the
immutable call type available to channel updates without loading result
validators. The shared `tool_outcomes.py` leaf defines its two receipt enums so a Portal adapter
can validate receipts without importing Pydantic. Public protocol imports
re-export those same types. LLM, Execution,
Memory, and Bunshin consume this protocol; none may define a private
tool-call or tool-result envelope. Received calls require an explicit call ID.
Only Pal-originated calls may allocate one through `new_tool_call()`.

Failed delivery may retain an owner's reported operation result and effect
receipt independently of its validation diagnostic. Execution renders those
fields as guidance metadata outside the normal-output budget.

Service consumers subscribe with `PortRegistry.observe(key)`. `ServiceRef` caches the published value; publication pushes replacements and withdrawal clears the slot. Consumers capture an instance for one operation; owners drain its work before closing resources.

`registration.py` owns qualified `(domain, name)` identities and the pure
identity-based claim/release reducer shared by registration owners and generated
formal relations.

`maintenance.py` declares the opaque maintenance owner token and the identity
predicate used by Core admission and generated Memory ownership models. Absence
is never ownership, and copying a token's diagnostic identifier grants no authority.

### Native service port roster

The root Native composition selects `NativePortRegistry`. The C++
roster owns ordered service-name bindings, immutable declared contract
identity, atomic batch publication, and exact withdrawal receipts.
The adapter retains Python values by opaque binding token and validates
Python Protocol contracts before admission. No duplicate Python
name-to-service or name-to-contract table is maintained. A replacement
keeps the published name's position; a retired owner cannot withdraw
another binding; a declared contract remains after its value is
withdrawn.

`ServiceRef` continues to read its cached extension value without a
registry lookup. The adapter updates it only from the exact native
publication receipt. Missing converter receipts are reconciled with
the committed native binding and reported rather than silently
succeeding. Existing Python lifecycle workers serialize the receipt
and callback-binding transaction at the language boundary; the
independent C++ roster is thread-affine and has no lock. This does not
change the underlying services or grant new permissions.
Temporary/legacy context composition is separate migration work.

`isolated_text.py` defines the plugin-facing contract for strictly routed
text generation. The captured endpoint identifies the configuration for
measurement and generation. The model owner supplies stable non-secret
configuration facts for cache keys. A caller supplies a system instruction,
a user text, an isolated scope, purpose and limits. The contract carries
no conversation state, tool surface or channel data. A transport failure
must propagate separately from an input budget refusal.

`native_text_endpoint.py` decodes the native catalogue's public presentation
receipt into this contract. It preserves integer precision and the portable
configuration format. It receives no private binding or transport handles
and cannot perform selection or initiate a model request.
