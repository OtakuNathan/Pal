# Native Telegram provider

Long Polling is the default. See [optional Webhook + SSE](../relay/README.md) for private transport selection, deployment and recovery. Both backends use the UpdateSource Portal contract and the same ingress and delivery code.

One continuous `pal.sidecar.v1` process owns the bot token, HTTP requests,
offsets, target bindings, button handles and delivery receipts. Resident
owns command semantics, approval authority and turn admission. The module
name in provider.toml selects the installed channel protocol in Resident.
The native package contains no Python entrypoint.

One libcurl multi loop services Portal, ingress, echo datagrams, Artifact
and the Bot API. Display traffic has its own HTTP slot. Outbound file
pinning and SHA-256 verification run synchronously on this owner before
multipart upload.

FIFO presentation is best effort. Buffered previews and immediate refusals
return their own tickets without waiting for unrelated Bot API requests.
Resident matches receipts by ticket within the mounted transport.

## Isolated checks

Use Bash from the repository root after building the native bundle.
Install C++20, libcurl, OpenSSL and nlohmann_json development packages.

```bash
mapfile -t pins < <(sed -nE '/^PAL_NATIVE_(JACQUARD|PORTAL|FF|LEASE)_INCLUDE_DIR:PATH=/s/^/-D/p' build/native-release/CMakeCache.txt)
cmake -S providers/telegram/native -B build/tg-poll "${pins[@]}" -DCMAKE_BUILD_TYPE=Release -DTG_LOOPBACK=ON
cmake --build build/tg-poll -j 2
ctest --test-dir build/tg-poll --output-on-failure
PAL_TELEGRAM_DIFF_DIR="$PWD/build/tg-poll/semantic-report" \
PAL_TELEGRAM_LOOPBACK="$PWD/build/tg-poll/telegram-sidecar" PAL_NATIVE_MODEL_BUILD="$PWD/build/native-release" \
  .venv/bin/python -m pytest -q tests/isolated_demo/developer/test_telegram_cpp.py
python3 scripts/native/spec/check_telegram_poll.py --jacquard build/native-deps/pins/jacquard-1a* \
  --jar tla2tools.jar --output build/tg-poll/tlc
```

The default fixture build accepts only a synthetic credential and numeric
loopback port. Tests use temporary runtimes and local HTTP peers. Jacquard
generates the Host, Poll, Stream and Journal relations. TelegramPollSafety checks ownership,
pending offsets and shutdown over the Poll graph. Payloads, authorization
and physical effects require separate runtime tests.

The differential cases require the Python Telegram SDK. They replay the same
updates through each provider and compare delivery, normalized model input,
actor and topic, reactions, command and keyboard layouts, authorization effects
and failure handling. Inspect the per-case JSON in `PAL_TELEGRAM_DIFF_DIR`.
The C++ poller leaves webhook configuration untouched and retries transient
attachment downloads even when an HTTP gateway returns a non-JSON 502.

## Production staging

```bash
cmake -S providers/telegram/native -B build/tg-release "${pins[@]}" -DCMAKE_BUILD_TYPE=Release -DTG_LOOPBACK=OFF
cmake --build build/tg-release
cmake --install build/tg-release --prefix "$PWD/build/tg-release/stage"
```

The staged provider in `channel/providers/telegram` accepts only the official
HTTPS Bot API. Back up the installed directory and roster, drain the previous
poller, replace the directory and merge `channels.telegram.launcher = "native"`
into `config/native_tool_providers.json`. Preserve the existing grants including
`on_request` for Artifact. Check load, cleanup and endpoint health. Stop the
candidate poller before restoring the previous directory and roster on rollback.
Never run two pollers with the same credential.

## Semantics and limits

* One endpoint per process. Polling preserves backlog. Local ingress completion
  advances the next offset. A crash before Telegram confirms it can replay an
  update. Ambiguous outbound sends are reported as failed without automatic retry.
* Routes include chat, topic and actor. Only user and chat/user bindings supply
  a default destination. Sleep and cache notices retain the observed route.
  Buttons are scoped to one message and mount. Reopen menus after replacement.
  Bunshin questions offer direct choices, Edit and Custom answer. Edit opens
  a separate ForceReply referencing the original option. The answer combines
  that option with the user's changes. Custom answers and direct replies to
  the question submit the user's text verbatim. A ForceReply is bound only on
  confirmed send, by chat, topic, actor, card and prompt message ID. A later
  prompt supersedes the old one. Input consumes the original submit handle
  once. The provider retains up to 128 recently answered card addresses for
  in-place resolution. Prompt deletion is best effort.
* After the local ingress stream accepts a user message, the provider attempts
  one 👀 reaction on that message. This is independent of typing, model start
  and final delivery. Callback buttons use their own acknowledgement.
* Typing follows turn observations independently of the legacy endpoint flags.
  Checklist sends use normal notifications. The channel installs both the
  command list and the Telegram commands button.
* Control and model menu replies edit the consumed message. A confirmed stale
  edit can fall back to a new message in the same topic. An unknown submission
  never triggers another send. Deactivated approval keyboards use a separate
  cleanup queue with up to three attempts. Retries cannot execute a decision.
* Photos and image documents travel as model image input. Voice, audio, video,
  video notes, animations, stickers and regular documents are ingested by
  Artifact. An animation with a document alias is imported only once.
* Model replies (including `/btw`), their UTF-16 segments and active text
  deliveries default to Telegram [Rich Markdown](https://core.telegram.org/bots/api#sendrichmessage).
  The provider forwards comparisons, tables, code and Markdown images without
  predicting parseability. It quotes Telegram button tag openers so only
  the interaction protocol creates buttons. Each segment renders separately.
  A Bot API 400 parse refusal retries that segment once as plain text with the
  same ticket and destination. Unknown delivery outcomes never trigger a resend.
  Errors, approvals and tool displays keep their own rendering.
  Approval cards render complete shell and standard input fences as literal
  preformatted text. Each segment uses its own UTF-16 entity offsets.
  Known control templates use literal text and Telegram formatting entities
  for both replies and edits. Split documents keep decoded plain text.
  Memory review updates and resolution reuse the keyboard message for the
  same actor, thread and batch. Field prompts have independent message IDs
  so a late reply cannot fill a different field. Saving returns to the original card.
  Cards and approvals put buttons on the last segment only. Image input and regular
  documents use separate paths. Document custody passes through Artifact.
* The candidate does not migrate Python interaction state or the
  MarkdownV2 conversion pipeline. Existing webhooks are left untouched. Check long approvals,
  outbound attachments, callback cleanup and reload on a test endpoint before
  retiring the previous installation.
