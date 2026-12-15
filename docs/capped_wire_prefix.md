# Cap the packed wire tail, retain the existing upload protocol

Apply after the four-shape contiguous prefix patches and the sealed-round
wire prefix patch. There is no new ABI change or new owner/lease/retired
state machine. The existing per-shape flags remain independent and default
OFF, and the same provider routes are eligible as in the sealed-round patch.

A lane remembers how many leading chunks have been packed and keeps append
authority for only its last packed block. That block grows geometrically
from 256 KiB up to 4 MiB. Only a sub-cap tail may be recopied while growing.
At the cap, append leaves all earlier chunk pins untouched and fills new
blocks as necessary. An oversized encoded item is split across blocks,
preserving complete UTF-8 code points. UTF-8 can leave up to three unused
bytes at a block boundary. The 4 MiB limit is for packed arenas, not for all
unpacked items, request wrapper pieces or model context size. There is no
fixed number of packed blocks.

The initial per-shape encoding and mutable merge seam are unchanged. The
Responses marker projection rebinds affected insertion coordinates onto
the exact new chunk pins. Marker digests and semantic paths are unchanged.
Suppressible preamble, HTTP upload cursor, read-only side question behavior
and independently pinned keepalive requests keep their original contracts.
Failure to reserve leaves the original sealed chunk inventory usable.

## Verification

- Native packer fixture covers exact-boundary marker placement, UTF-8 split,
  old request pins, a fork, reserve refusal/retry, and a near-full tail
  followed by an oversized sealed item and another small append.
- Native shape corpus exercises Responses, Chat Completions, Anthropic and
  Gemini with three sealed tool rounds, including an oversized Unicode
  tool result. It also checks a delayed Responses heartbeat after crossover.
- A/B captures from the prior unbounded and current capped image modules
  have equal outgoing bytes. The previous full native Dialogue tool-loop
  fixture can also load the rebuilt capped model images (no model-host ABI change).

## Performance boundary

Forced rollover is reported separately: at 1 KiB per append, one 4 MiB
boundary is rarer than 1% of requests. A pooled p99 can miss that event.
The companion measurement uses the actual old and capped packing helpers
and the earlier isolated lease arena on the same pinned Xeon core. The
next 1 KiB is appended to an already-published full 4 or 16 MiB prefix.
This measures packing/publication only, not host dispatch, JSON conversion
or provider latency. Upload read-through is measured separately using local
16 KiB cursor reads; no network upload is timed.
