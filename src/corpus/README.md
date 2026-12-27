# Offline fixture corpus (python_boundary_corpus)

Python comparison files live under [tests/native_support/corpus](../../tests/native_support/corpus/).

Immutable replay packages plus their verified read-only readers, shared by the
native edge, the production-Python reference child and the isolated demo. This
module owns the package bytes, the format, verification and the readers. A caller
owns its view and cursors; gates, services and gate execution belong to the edge.

## Implementation map

| Path | Role |
| --- | --- |
| `packages/<script>.<wire>.<sha256>.palcorpus` | Immutable authored packages, one per `Replay` × `Wire` selection (11 × 2). Committed bytes; never written at run time. |
| `pal_native_corpus.py` | Python reader: `open_fixture`, `FixtureView.records`/`close` (`tests/native_support/contracts/pal_native_corpus.pyi`). |
| `fixture_corpus.cpp` | C++ `select_fixture` and `read_fixture_input` from `include/pal_native/fixture_contract.hpp`. The pinned edge adapts these envelopes to `UserInput` in `python_edge.hpp` via `fixture_input`. |
| `author_corpus.py` | Deterministic authoring tool for the packages; `--check` proves the committed bytes still match this source. |

## Resolution without a mutable index

A selection is not data. `select_fixture(ReplayInput)` resolves it to the single
content-addressed file `<script>.<wire>.<sha256>.palcorpus` and verifies that the
file's SHA-256 equals the digest carried by its own name.

The packages directory is, in order:

1. `$PAL_NATIVE_CORPUS_ROOT` (the packages directory itself),
2. the `PAL_NATIVE_CORPUS_PACKAGES` compile definition, if the build supplies it,
3. `tests/native_support/corpus/packages/` under the source checkout.

The Python side never invents a location: `open_fixture(file, script, wire,
sha256)` takes the path and expected digest from the same `FixtureCorpus`
descriptor the caller received. The packages live outside every run root, so one
file and digest outlive every incarnation; nothing regenerates or mutates them.

Python consumers put `tests/native_support/corpus/` on `sys.path` (or `PYTHONPATH`) and
`import pal_native_corpus`. The type contract stays in
`tests/native_support/contracts/pal_native_corpus.pyi`; it is not copied here.

## Package format

UTF-8 text, LF-terminated lines, SHA-256 over all bytes:

```
#pal-native-corpus/1<TAB>{"format":1,"script":"ordinary","wire":"openai_completion","streams":["ingress","tool_schemas","provider_frames","tool_responses","transport_responses","schedule"]}
ingress<TAB>{"message_id":"msg:1","text":"...","binding":"binding:1"}
...
```

The header is canonical: that exact member order and stream list. Records are
grouped per stream in the six-stream order above and carry exactly the declared
public keys in the declared order (`TypedDict` order). `ProviderFrame.payload` is
tagged so exact wire bytes and ordered JSON stay distinguishable:

```json
{"kind":"json","value":{...provider frame object...}}
{"kind":"bytes","value":"<RFC 4648 standard padded base64>"}
```

Records are deltas of one run: consecutive `request` ordinals per incarnation,
consecutive `frame` ordinals per request group, `reply:N` for the Nth locally
accepted reply.

## Verified before any input is exposed

Both readers reject a missing slice, a digest mismatch and a malformed package
with a diagnostic; a read error is never end of input. Verified statically at
open, before a single record is returned:

- SHA-256, header magic/version/stream list, and that the stored selection equals
  the requested `(script, wire)`;
- stream discriminants and exact record keys, including the `Rendezvous`/`FaultStep`
  split and `return`/`error` and `delivered`/`failed`/`uncertain` variants;
- ordering: streams grouped in the canonical order, request groups contiguous
  starting at frame 1 with exactly one `last=true` on the final frame, request
  ordinals restarting at 1 per incarnation, `reply:N` slots contiguous per
  incarnation, schedule rows non-decreasing in `occurrence` per gate;
- static correlations: unique non-blank ingress `message_id`s and tool names,
  unique `(incarnation, call_id)` and `(incarnation, reply_id)`, and `stimulus`
  equal to the selected script;
- the `restart` slice cut: incarnation 1 carries only the admitted turn's first
  request group and its ordered tool bodies, no transport response is allowed,
  and incarnation 2 is restore-only, so any post-cut send, reply slot or restored
  row is rejected rather than skipped;
- non-empty `ingress`, `tool_schemas` and `provider_frames`.

Runtime correlation stays with the consumer and is not pre-decoded here: a model
send is matched by request ordinal, frames by frame ordinal, a tool body by the
accepted `call_id`, and a remote response by the locally bound `reply_id`. A
mismatch fails the replay; neighboring records are never served and fixture data
is never evidence. `author_corpus.py` additionally asserts that every published
handler output belongs to a call that actually appears in the wire frames.

The two lease-race packages carry exactly the rows their shared program holds:
`priority_and_barriers` has one `first_tool_in_flight` occurrence 1 rendezvous for
one admitted turn whose mid-turn interjection is merged at the post-batch safe
point (one terminal `reply:1`, no second opening); `stale_teardown` has one
`model_stream_open` rendezvous at occurrence `1 + first turn's model sends` for
the successor's first send, with `reply:1` from the finished first lease and
`reply:2` from the finished successor.

The C++ surface exposes only the indexed ingress view, so `select_fixture` and
`fixture_input` verify the digest, the selection header, stream grouping and every
ingress record they can expose; the identical bytes are fully verified by the
Python reader. `fixture_input` returns `std::nullopt` only at the verified end of
the ingress stream and throws (never EOF) on a malformed record or read error.

## Authoring

```bash
python tests/native_support/corpus/author_corpus.py            # rewrite packages
python tests/native_support/corpus/author_corpus.py --check    # verify committed bytes
```

Authoring is deterministic (no clocks, no randomness, fixed member order), so
`--check` is stable. `pal_native_corpus.pyi` and `include/pal_native/python_edge.hpp`
remain the contracts; this directory only supplies and verifies their data.
