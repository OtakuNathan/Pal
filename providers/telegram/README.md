# Telegram channel provider

The platform bundle uses Long Polling by default. [Webhook + SSE](relay/README.md) is an optional self-hosted installation.

The [C++ sidecar](native/README.md) has its own build and manifest. The
following notes describe the Python provider and its release history.

This provider is loaded exclusively from
`<runtime_root>/channel/providers/telegram/`.

Its runtime-owned implementation and manifest live in that provider directory.
Each configured endpoint keeps provider-owned mutable state in
`<runtime_root>/data/channel/<endpoint_id>/state.sqlite3`. The central Pal
database owns only endpoint registration and lifecycle projection.

Inline-keyboard callback mappings and native Telegram message targets are
durable provider projections. Human-review truth and decision validity remain
owned by Bunshin.

Remote execution approval uses the same execution-owned approval flow as TTY
and desktop_avatar. The card is delivered only to the channel that requested
the operation. Telegram callbacks must come from the paired user who owns the
card, in its original chat; the verified Telegram sender becomes the approval
actor. Approval is single-use. A provider may set an explicit deadline. Otherwise
the keyboard stays valid until a decision or cancellation of its owning request.
Telegram removes the local binding immediately and retries keyboard cleanup
asynchronously. Expired and cancelled cards show that no grant was issued. “Approved once” confirms authorization,
not successful execution; the operation reports its result separately.

Version 0.3.4 separates interaction details from decisions. Approval requests,
Bunshin questions and architecture reviews send their details first, followed by
one short decision message replying to those details. Short details remain chat
messages; text exceeding `send_policy.max_message_chars` (capped at Telegram's
4096 UTF-16 units) is sent intact as a UTF-8 Markdown file. Other oversized
interaction cards use the same presentation.

Version 0.3.5 renders interaction message bodies through the same MarkdownV2
converter as ordinary replies, including in-place keyboard updates. Producers
own headings, emphasis and grouping in ordinary Markdown; this provider does
not define slash-command-specific layouts. Button labels remain plain text.
A rejected Markdown format is retried without formatting, preserving the
same keyboard and action mapping.

Bunshin's existing task YAML and architecture Markdown attachments are sent
before the decision card. An identical delivered text attachment is reused as
the details, rather than uploading or pasting it again. A failed upload prevents
the dependent keyboard from appearing. Short sudo descriptions preserve command
and stdin code blocks using the existing Markdown renderer.

Decision messages are limited to 1024 UTF-16 units and keep the original action
mapping. Bunshin question buttons display A/B/C while returning the unchanged
producer-owned answers. A changed document withdraws the previous keyboard and
creates a new card; callbacks must match the current card's message ID as well
as its original chat and owner. Details and card targets survive provider restart.
Resolution edits only the short card. A failed close revokes its local actions
but retains the target for a later close retry.

These presentation changes use the existing interaction and attachment contracts.
Activate the updated Telegram provider at an idle boundary; no Pal core restart,
native binary replacement, Bunshin data migration or worker upgrade is required.

Build and install the provider independently from Pal core:

```bash
scripts/build_provider_packages.sh
pal provider install ./dist/providers/pal_channel_provider_telegram-*.whl \
  --runtime-root ~/.pal
```

The wheel is a versioned provider artifact, not a request to install its code
into Pal's shared Python environment. `pal provider install` validates and
atomically publishes its payload under the runtime root, archives the previous
copy, and leaves endpoint configuration, credentials, and provider data alone.
The CLI installation requires Pal to be stopped; start it afterward to load the
new generation. For online installation use `install_package` inside Pal and
check `inspect_package_status` for the coordinated activation result. For an existing
provider updated directly on disk, use
`manage_plugin(name="telegram", operation="reload")` at an idle boundary;
rescan alone does not reload existing provider code. If online installation
already activated the provider, do not reload it again.

### Native physical contribution (0.3.6)

This version also packages `native_physical.py` and declares its
Native physical adapter in `provider.toml`. The existing legacy
entrypoint remains unchanged. The independent Native Resident can mount
the real installed provider through the explicitly bound language image
without constructing the Python ChannelRuntime or provider manager.

The contribution reuses Telegram's SDK polling, exact configured
pairing and Markdown renderer. It preserves the update backlog at
mount, forwards normalized human text, file references and inline image bytes
(the channel owns identity, message/thread IDs and reply targets),
uses the existing receipt reaction, and batches ordinary streaming
text until its terminal physical delivery. The fixed Memory sleep
notice uses the same exact observed reply authority. A failed or
unconfirmed send is not acknowledged or automatically replayed; a
plain-text formatting fallback is allowed only after a definite
Telegram entity-parse rejection. SDK startup and shutdown require
real receipts.

### Incoming files

Photos and image documents use the inline image path. Other files, including
Markdown, use the mounted Artifact module before the user turn starts. The
provider checks the paired sender, download size (at most 20 MiB) and byte
count. The owner stages a private copy and registers a managed original in
the same scope used by the resident's artifact tools. The user message
contains the sanitized name, byte count, artifact ID and optional caption.
It carries no file body, provider URL or Telegram file ID. A caption that
starts with a slash stays part of the attachment message.

Telegram file lookup and byte download each retry transient network errors
twice, after 0.5 and 1.5 seconds. A download retry reuses the file lookup.
Bad requests, rate limits, cancellation and incomplete bodies stop that read.
The provider logs the stage, attempt, exception type and retry decision
without file IDs or URLs. Retries never include Artifact ingestion, queue
submission or receipt delivery.

Use `inspect_artifact_info` for managed paths and `read_file` for text.
The receipt reaction follows local queue acceptance. A rejected queue
offer retires the staged artifact. An absent Artifact owner, incomplete
download or failed registration produces a channel error without forwarding
the caption alone. This requires the paired execution facet and Artifact
plugin with channel intake support.

### Native Memory review projection (0.3.7)

The installed Native contribution now advertises interactive Memory
review presentation. It consumes only the Native
`memory_candidate_approval` projection: review details, opaque buttons
and an optional whole-value text prompt. Long details are sent intact
as a UTF-8 document. A physical reply maps back to the exact
chat/thread/actor and current card message, not an action argument.
Selections and text corrections are sent as normalized interaction
events to the Native Memory Owner, whose revision and persistence
checks remain authoritative. Telegram does not decide whether a
candidate is saved.

New UI mappings are published only after all physical send receipts.
Replacement invalidates the old local tokens before withdrawing old
keyboards. A selection attempt consumes the physical card revision;
an unconfirmed attempt requires reopening the review. Stale callbacks
or replies to old Memory prompts cannot become new decisions or model
messages. These mappings are ephemeral to the current physical mount;
after restart use `/memory_review` to reopen the durable review.

The legacy interaction/approval store remains untouched. Other
interaction types and remaining general
status/UI parity are still separate cutover gates.

### Native model-switch confirmation (0.3.8)

The physical Native contribution additionally advertises the explicit
model-confirmation capability. The native resident owns the pending
switch, compact/direct policy and exact actor-scoped confirmation.
Telegram renders the detached target details and confirmation button.
In 0.3.24 the resident can close an assistant message with `message_end`
while keeping the turn open. The provider passes that message to the existing
Telegram stream handler as `DONE(tool_calls)` and awaits the ordered send.
An unadmitted suffix and its boundary may arrive in the final batch. Only
the terminal batch retires the reply route. Deploy the provider with the
matching resident to avoid losing tool-round text.

Since 0.3.23 a resident can also offer a separate Back to models button.
Going back retires the pending switch and reuses the message for the
directory. Only confirmation reserves the message for a switch receipt.
Telegram binds each physical callback to an opaque native card/token
and rejects stale, wrong-message/thread/actor and repeated physical
selections. A new model card in the same actor scope retires the older
keyboard. Telegram never supplies model settings or calls any legacy
control handler. The user can still use `/confirm`; a button is only
another presentation of the same native pending permit.

### Native fixed cache reminder presentation (0.3.9)

The physical-only provider opts in to a separate `cache_notice`
presentation capability. Cache reminders are now projected as one
estimated-deadline message with three opaque buttons; they do not
enter the Memory or model-confirmation callback namespace. The
Telegram lane retains the exact chat/thread/actor and returned SDK
message ID for withdrawal. It never interprets a cache epoch, decides
whether to Compact, or performs any model-side action.

A withdrawal can still join after the selected route moved to a new
human message. If a show had an unknown SDK receipt, no selection is
published and withdrawal reports the unresolved physical effect
instead of claiming success. The independent resident mounts the actual estimated-deadline
timer and exact human actions only when the Cache Reminder declaration
is enabled. The physical capability alone cannot mount the business
owner. Automatic paid keep-alive is a separate Model-owned obligation.

### Native hot Compact result (0.3.10)

The provider explicitly opts in to `cache_hot_result` in addition to the
cache reminder card capability. The Resident may publish one detached
fixed outcome on the exact previously selected ordinary reply route after
the hot Compact transaction joins. No caller-supplied result text, new
reply handle, or automatic retry is accepted. A committed Memory review
projection may accompany a successful result; its native approval binding
is published only after the complete physical receipt. An older provider
which only advertises the reminder card capability does not authorize
automatic hot Compact.

### Native reset confirmation (0.3.11)

The installed physical provider explicitly advertises the
`reset_confirmation` capability. The Native Resident owns the exact reset
offer, human scope, expiry and two one-use opaque choices. Telegram renders
Confirm Reset and Cancel, maps callbacks only to the matching live card and
message, and forwards the detached selection. Rendering or callback receipt
is not confirmation of a successful reset. A renewal replaces the old card;
a stale, cross-scope or replayed selection cannot reset history. Providers
without this capability continue to render the existing textual confirmation.
Neither the card nor callback transport grants model or tool authority.

### Native model and thinking menus (0.3.12)

The installed physical provider explicitly advertises `model_menu`.
The Native Model/Control owners issue the model directory and allowed
thinking-level choices with exact opaque tokens. Selection uses the same
native model assessment, confirmation and effort-setting transactions as
the existing text commands. The provider renders labels and returns only
the selected token; it never constructs an endpoint request or slash
command. Browsing menus are scoped, one-use and generation-bound.
They remain available until replaced or invalidated. The resident checks
a separate five-minute deadline on model switch confirmation. A stale, wrong-scope or replayed choice is refused. A provider
without this capability retains the complete existing text view.


### Native slash-command menu (0.3.13)

The installed Native provider receives the owning Control route
catalogue through its physical mount binding. It publishes exactly
those public names and descriptions using the existing Telegram SDK
menu presenter after the paired transport starts. The provider does
not reconstruct a command registry, add private confirmation/quit
entries, or send a catalogue to the model. A failed optional Telegram
menu publication is recorded in the existing provider status and log;
the authenticated input transport continues.


### Native human control panel (0.3.14)

Capable installed Telegram channels render the Native Control Owner's
`/control` panel using the existing opaque physical card projection.
Only a matched callback in the original chat/thread/actor and physical
message can forward the opaque choice. Native owns the separate panel
family, one-use permit, expiry and mounted route. The provider never
reconstructs executable command text or domain parameters. New panel
and model/reset cards retire their related old physical keyboards;
the Native owner independently refuses stale/foreign/repeated choices.
The reset button opens the existing confirmation card, not a committed
reset. A consumed or replaced panel can be reopened with `/control`.

Since 0.3.25 a terminal text reply to a panel selection replaces the
consumed card and clears its keyboard. A submenu still edits the same
card with fresh buttons. Long replies continue in the original topic.
Only a confirmed stale target permits a replacement send after an edit fails.

### Native task completion notices (0.3.15)

A paired Telegram endpoint can deliver a plain task result after the
opening turn has finished. The provider checks the original chat, thread,
sender and endpoint against the persisted task route and current pairing.
The message uses a separate delivery ticket and leaves any streamed answer
intact. A failed send with unknown extent is reported as uncertain, including
when an earlier text segment may already have reached Telegram. Task notices
require the corresponding native channel package and physical image ABI 35.

### Native task attachments (0.3.16)

The optional task attachment capability uses physical image ABI 36. A
task result can contain several files followed by the final summary.
The provider checks the original scope, pins the file bytes, verifies the
producer's content digest and rechecks current pairing before sending to
the original topic. The SDK receives the requested filename and caption.
Local artifact paths and delivery tokens stay outside the message.

### Native task interactions (0.3.17)

Physical image ABI 37 adds an opt-in task card presentation. The provider
checks the paired user and topic on delivery and again on selection.
Telegram sees an ephemeral callback key. Manager decision tokens, action
arguments, and workflow identifiers stay in the task domain. Clarifications
accept one custom answer per line for multiple questions. Architecture
edits require a reply to the corresponding prompt. A stale reply is
consumed locally and cannot become a new user turn.

A callback acknowledgement only confirms local admission. Wait for the
resident's decision receipt. If the receipt is unknown, check task status
before taking another action. Card handles are local to the current mount.

### Task Memory review (0.3.18)

Physical image ABI 38 adds a separate task presentation for an already
staged native Memory review. The initial card goes to the task's bound
topic. Follow-up actions use the ordinary Memory review interaction path.
A successful channel receipt only confirms presentation. Long-term writes
require the separate human submission and producer validation. If no
candidate survives normalization, the channel receives only the diagnostic.

### Default task destination (0.3.19)

An explicit task rebind can select this endpoint by name. A paired
`chat_user` binding supplies the chat and actor. A `user` binding uses the
direct chat for that user. A chat-only binding has no unique actor and
publishes no default. The provider snapshots the default at mount time
and checks the binding again before presentation. The default has no
original message ID or topic. A reply to the originating endpoint keeps
its exact message and topic instead.

The resident passes the private route through physical ABI 39 to the
owned task facade for that turn. The tool accepts no chat or user IDs.

The native physical endpoint presents Execution consent requests on the
originating chat and topic. Only the original actor's callback on the exact
card can answer once. Text replies and model output cannot approve a request.
Oversized details are delivered as a plain text document before the keyboard.

### Tool result echoes

`TelegramToolRenderer` displays only Checklist changes. It sends a single
progress card in the originating chat and topic, edits the card as steps
finish and removes it on completion. Ordinary tool receipts, including
successful and failed `run_shell` calls, produce no Telegram messages.
Execution approval requests and the assistant's reply use separate paths.
Change the display policy in `native_physical.py` and reload the provider.
