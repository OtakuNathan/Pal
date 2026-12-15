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
