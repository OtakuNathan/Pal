# Tool output snapshots

Large tool output is delivered as a bounded head/tail preview and the path of an
immutable UTF-8 output file. Each reference states its coverage: a complete result
text, a named content component, captured stream intervals, or unknown for legacy
references. A component attachment does not imply complete result coverage. The
budget boundary saves the full pre-budget result text unless an existing file's
size and digest match that text. Search files with `rg` or read selected lines
with `read_file`. Short statuses and errors remain inline.
`read_file` keeps its existing line/range schema; unusually long lines can be
examined using ordinary shell text tools. A truncated oversized source line receives
a conditional shell inspection/edit hint; `edit_file` still requires complete
affected lines. Query limits and artifact page/block selection are unchanged.

The default per-result inline limit and head/tail preview allowance are both
5,000 characters. Oversized results share the inline limit between the preview
and snapshot reference, so the actual preview is slightly shorter. Required
delivery metadata remains outside the preview. Configure these independently with
`[budget].default_max_result_size_chars` and `[budget].active_tool_result_preview`
in the runtime's `config.toml`. Token limits can further reduce the inline limit.

The file is a historical copy, not a claim about the current resource. A fresh
read/query may be appropriate when current state is needed. Never automatically
repeat a side-effecting command to recover output. Failure status, effect outcome,
and next-action affordances remain outside the output preview. The preview budget
does not remove the required status/path envelope when the configured budget is
smaller than that envelope.

## Ownership

Execution owns `ResultSnapshotStore`; IR carries typed `ResultSnapshotRef` values.
Only explicit IR references acquire ownership. An arbitrary path mentioned in
output or source text does not. L1 acquires successor references before releasing
old references during replacement; prepublication validation rejects malformed
paths. Pending delivery, snapshot reads and an in-flight model request also pin
files. A running native shell independently leases the snapshots visible to its
launching request until observed execution termination or explicit session cleanup;
compact and later requests cannot revoke that lease. The resident recovery owner
also pins references belonging to its latest durable L1. A successor checkpoint
or journal record must become durable before it releases predecessor references;
write failure retains the previous recovery point's files. Searchable conversation
archives store only the initial delivered preview and acquire no output-file lease.
Once the last owner is gone, Execution deletes the managed file.

Execution extensions acquire that independent lease with
`ResultSnapshotStore.lease_request(turn_id)` and release its returned owner with
`release(owner)`. This public extension API is used by `pal-shell-native` outside
the Pal repository; a missing in-repository caller does not make it unused.

Reading a snapshot does not create another snapshot and grants no edit authority
over the original resource. File tools reject modification of a managed copy.
This is a file-tool contract, not a sandbox against arbitrary shell commands.
`edit_file` still requires a valid delivered `read_file` of that source.
When a source read itself overflows, only the source ranges actually shown in its
preview acquire authority; the full copy does not grant authority for omitted text.

Semantic compact may return `retained_result_refs` containing IDs from its
visible source inventory. Duplicate IDs collapse and unknown IDs reject the
candidate. A prose mention alone does not select an ID. For opaque windows
the resident intersects visible replay handles with known source IDs. It
never infers references from encrypted content or accepts a model-supplied
file path. The summary acquires the selected references in the same
L1 replacement that retires old L; R is unaffected. Omitted references retire once
in-flight pins are released. Snapshot refs persist in runtime checkpoints; restore
reconstructs L1 ownership before sweeping orphaned managed files. No user-turn TTL
is applied. Missing files are unavailable evidence, not replay authorization.

Resident files live under `data/result-snapshots`. Bunshin uses its own writable
run directory; it does not acquire access to other roles' output. A persisted run
must retain its output directory alongside its checkpoint.

## Shell and compatibility

The built-in shell and native extension copy oversized stdout/stderr incrementally
before their original output resources retire. The native extension saves one
readable receipt containing the operation status followed by captured stdout and
stderr. The native shell applies the inline character limit to stdout and stderr
combined. Its model-facing tool metadata carries status and returncode even for
empty output. Oversized output includes a head/tail preview and one file link.
Background observations may cover only new byte intervals and label their offsets.
Remote transport keeps its existing incremental download and capacity rules.
Snapshot creation and L1 delivery precede output acknowledgment.
Failed delivery retries output preparation, never command execution. ACK retry
does not create another L1 event. A save failure delivers an honest error without
acknowledging or releasing native output. `read_shell_session` can retry a failed
session's captured export; a one-shot result without a session supplies an
`output_ref` for `read_shell_session` / `release_shell_session` instead. Release is explicit abandonment, never a
consequence of a disk error. Generic save failures preserve validated structured
results and host context/control messages while marking the model preview incomplete.
All successful handler and discovery-tool results use the same budget boundary.
`search_tools(domain=...)` without a query returns the complete compact directory;
large directories use this ordinary snapshot mechanism and `read_file` line ranges,
with no separate directory cursor. `search_tools()` lists available domains;
ranked query hits retain their independent 3-default/5-maximum limit.

`read_tool_result` and the `paged` invocation variant are retired, including
legacy handle storage, restoration/migration, and pager TTL configuration. The
execution state port accepts only the current snapshot format. Output snapshots
live by L1 ownership and active pins, not a turn-count TTL. Business-query limits
and cursors remain part of their respective tool contracts.

No runtime activation or model API calls are part of this change's offline tests.

Offline streaming sample on the development host: copying 32 MiB of stdout into
an immutable snapshot used about 1.01 MiB peak traced Python allocations and took
0.44 seconds; the preview was 1,026 characters. This measures the copy/preview
path only, not process RSS, remote transport, or model behavior.

## Content capture and PDF pages

Browser text, links, accessibility snapshots, find/evaluate output, layout and
click tab listings retain captured content in receiving-runtime files. Preview
limits do not cut the saved content. Network request bodies remain bounded
samples, with capture status, truncation and known original character count;
unsupported bodies and Request streams are explicitly unavailable.

PDF parsing produces an index for every original page, including blank and
unprocessed pages. Each processed page has text and a full-page image when
those processing steps succeed. The flat text includes page headings; index
line ranges point to page text. `max_pages` limits processing, and failures or
limits produce partial status with per-page evidence. Legacy textless/fallback
image settings no longer select pages. PDF pixels are imported on demand using
`import_artifact` with an indexed image path, then injected only if the model
supports vision and its image budget permits.
