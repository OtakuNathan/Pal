# Opt-in Responses HTTP contiguous committed wire

Based on Pal main `4741e8b1110776f6c9edbd903eeee1c5e2dcf7d4`. Build with
`-DPAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX=ON` to enable it. The default is
OFF. Rebuild host and all model images together (wire value ABI 103, Host
SO 171); this is not an independently hot-swappable shape image.

- The stateful Responses HTTP generation path packs ordinary Resident L into
  a resident-owned contiguous byte allocation. New committed detached
  history extends only after matching the previous exact sealed slices and
  encoding policy. An incompatible replacement gets a new projection.
- Reserve starts at 256 KiB and grows geometrically on capacity rollover.
  Unchanged L is never copied on a warm hit. In-capacity append copies only
  newly encoded segments into previously unused bytes. Cold packing and
  growth do copy the existing prefix. This patch does not replace the JSON
  encoder's temporary strings or remove libcurl's read-callback copy.
- Published ranges pin backing memory, not the append authority. An upload or
  retained heartbeat can have an old range after growth; owner-local append
  writes disjoint bytes. HTTP keeps its existing cursor and close receipts.
  The optimized path does not introduce a read lock across requests.
- Exact marker sites are rebased, not recomputed; the digest, selected
  locations, and request bytes are unchanged. Suppressible preamble items
  remain individually droppable. Envelope and mutable R stay request-local.
- A side question can borrow an exact compatible projection. If its captured
  history is older or has different slices, it projects that captured
  snapshot without evicting the active resident arena. It does not publish
  history or change any scheduler permissions. The existing compact/side
  exclusion is unchanged. This does not add independent dual generation
  scheduling or optimize semantic compact, other shapes, or WebSocket.

## Differential checks

Build the native shapes-only targets with the repo's usual pinned
dependencies, once with the option OFF and once ON. Use the driver
from the ON build for both runs (example directories `build-off`, `build-on`):

```sh
build-on/native_shape_image_offline_driver --responses-prefix openai_response \
  build-off/pal_model_openai_response.so baseline > /tmp/pal-prefix-old.wire
build-on/native_shape_image_offline_driver --responses-prefix openai_response \
  build-on/pal_model_openai_response.so arena > /tmp/pal-prefix-new.wire
cmp /tmp/pal-prefix-old.wire /tmp/pal-prefix-new.wire
```

The offline image test uses finite transport ports and compares raw request
bodies, including after capacity rollover, a delayed heartbeat after the old
allocation retires, a frozen BTW snapshot during ordinary progress, and a
replacement cut. The latter stands for an already published compact result;
it does not run the whole Resident compact or tool scheduler.
