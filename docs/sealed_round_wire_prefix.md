# Seal each completed model/tool round into wire L

This follow-up applies after the Responses, Chat, Gemini and Anthropic
contiguous-prefix patches. The existing per-shape flags remain independent
and default OFF.

## Ownership and boundary

- History still owns the durable transcript, turn identity and round
  checkpoint. The active user turn can contain multiple completed rounds.
- After a successful round checkpoint, Dialogue publishes the last visible
  message identity in the completed batch. This is before an interjection is
  allowed to author the next R. A partial batch or unsuccessful checkpoint
  cannot advance the published boundary.
- For the next ordinary HTTP opening, the wired shape proves that this
  boundary is present exactly once in the admitted active input. It composes
  the previous wire L plus the sealed active prefix using immutable
  message-range pins. The remainder is R. No message text is moved or copied
  in deriving the partition. Final textual rounds do not open another
  model round; after turn closure their history appears in settled L on the
  next opening.
- This is a wire-only view: admission/counting, response hooks, recovery,
  canonical History and journal format still receive the original request.
  Message regions are retained, so Responses tail markers use the exact
  same semantic positions. Existing shape code still owns any mergeable
  suffix delimiters. If exact reuse of previously encoded ranges cannot be
  established, the shape rebuilds safe bytes using existing projection rules.
- Side reads, hot compact claims, Chat explicit/hybrid markers, Anthropic
  economic/paid routes and Gemini parent continuation keep the old layout.
  A missing or ambiguous boundary also leaves the original layout intact.
  This does not replace the existing arena allocation owners or change any
  keepalive policy.

The model/host context ABI has changed (shape version 104 plus the existing
mode bits, host SONAME 172). Rebuild the host, resident and all dependent
model images together; do not hot-swap one rebuilt image into an old host.

## Verification

`ctest -R 'sealed_round_prefix|prefix_snapshot|native_shape_image_'` exercises
the native converter images. The new round corpus compares exact outgoing
bytes with and without a published boundary for three batches of three tool
results under the same user turn. Manifest behavior is checked using arena
growth, a retained pre-growth request, an unknown boundary, an interjection
in the next active suffix, and a read-only side request. Responses uses
explicit marker selection. Use `native_dialogue_tool_loop_test` in a full
native build to also exercise the Dialogue / Model Host / HTTP route.

## Checkpoint experiment at a tool-round fence

The isolated drivers have a second path for measuring a candidate durable
representation. It leaves the Resident journal and active projection above
unchanged. A tool round may end with results even if no more model calls
will occur. The separate optional `pal_model_round_receipt_v1` entry accepts
a complete ordered set of matching calls and results. The first segment
includes the opening user message. Each following one begins with the
assistant. The caller owns turn identity and must supply only committed
batches for the same turn. The receipt alone cannot establish that a
batch is committed.

The experiment uses ordinary text and tools with a fixed policy. Each
receipt supplies one sealed upload pin and its index. The next request
splices that same backing storage. The storage task holds its own pin
and detached facts and packs the journal delta on the FF lane. It never
calls a shape function. Packing still copies bytes into the storage
envelope. The task can run before or after the next request is built.

Queue acceptance advances the candidate cursor only. A terminal metadata
write joins all preceding round writes on the single FIFO. An interruption
without a terminal write uses flush. Failure to pack or persist a round
prevents later writes from certifying a prefix across the gap. Recovery
can still expose the preceding durable prefix. The synthetic terminal
marker tests ordering only. It does not stand in for a final answer.

The round binding is distinct from the closed-turn binding. In particular
Anthropic can merge tool results with a subsequent user message. Reusing
the final row requires immediate generation or a continuation starting
with the assistant. Interjections, replay, mismatched calls and unknown
seams require the original IR path. Production adoption also needs the
actual endpoint policy and a versioned History reader that restores the
active turn and its reference custody. Never feed the synthetic cut keys
to the Resident recovery path.

Build `native_closed_wire_probes` and run
`pytest tests/isolated_demo/developer/test_native_lr_projection.py -k round_fence`
with `PAL_NATIVE_MODEL_BUILD` pointing to the build. Each shape compares
four successive requests against independent full projections and the
restarted archive against one original IR turn. The fixture also covers
no next request, invalid batches, and a failed second capture on both join
paths. It checks backing identity and bytes, not a wall-clock speedup.
