# Full-replay Gemini and non-economic Anthropic contiguous prefixes

Apply after the Responses contiguous-prefix patch on Pal main
`4741e8b1110776f6c9edbd903eeee1c5e2dcf7d4` and its Chat Completions
follow-up. There is no additional image-layout ABI bump. The flags
below are independent and default OFF:

- `PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX`: ordinary full-input Gemini
  Interactions HTTP with no bound continuation policy.
- `PAL_NATIVE_ANTHROPIC_CONTIGUOUS_PREFIX`: ordinary Anthropic
  Messages HTTP with no `anthropic_cache_policy`.

The model owner uses the same append-only resident allocation and
range pins as Responses/Chat. It packs the already sealed chronological
lane and the already sealed system lane independently when either lane
accumulates multiple chunks. The C++ transport continues to consume its
normal manifest and owns each backing allocation for the lifetime of its
outstanding slices. This does not change logical History, side-question
capture, the interrupt/close protocol, or the compact barrier.

For Gemini, steps are complete input items; the escaped fixed
system instruction is a separate run. Per-request instructions are not
baked into that run. The server-parent path, parent offset/digest and
full replay fallback do not enter the optimization.

For Anthropic, only closed chronological rows are packed; the existing
seam for the last mergeable row remains separate. Fixed system blocks
are independently packed, and per-request system blocks remain
temporary. The economic wire-site plan, marker placement, heartbeat and
hot compact proofs are untouched.

## Differential check

Build the native shapes-only driver and both images with the repo's
pinned dependencies twice, once with the two new options OFF and once
with them ON. With the same driver for both runs:

```sh
for shape in anthropic_messages gemini_interactions; do
    build-on/native_shape_image_offline_driver --ordinary-prefix "$shape" \
      "build-off/pal_model_$shape.so" baseline > "/tmp/$shape-old.wire"
    build-on/native_shape_image_offline_driver --ordinary-prefix "$shape" \
      "build-on/pal_model_$shape.so" arena > "/tmp/$shape-new.wire"
    cmp "/tmp/$shape-old.wire" "/tmp/$shape-new.wire"
done
```

The corpus traverses real image encoding and the upload cursor at a
finite transport port. It covers fixed and request-local system text
(including escaping and Unicode), whether adjacent users merge or
remain separate, submitted cancellation, same-input repeat,
capacity rollover and an append within capacity, a side snapshot across
a main update, and a replacement cut. It is not a live provider test
or a benchmark of production latency.
