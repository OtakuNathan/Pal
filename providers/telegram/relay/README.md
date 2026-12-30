# Optional Telegram webhook relay

## Choose an installation

The platform bundle includes the native Telegram Sidecar. Normal installation
uses Long Polling with no relay, extra daemon or public address. The Python
provider wheel is a separate legacy artifact. Do not install it over this
Sidecar. The native installer archives the old payload and any changed roster
under the runtime's packages/previous/provider/telegram directory.

Self-hosting adds an HTTPS webhook endpoint and an outbound SSE connection.
The VPS can see and supply user inputs including approval callbacks. Only
use a host you trust with this authority. Telegram credentials stay on the
Bot owner's machine. The Sidecar still needs Bot API connectivity for getMe,
menus, downloads, reactions and replies.

## Build the Linux service

Build on the target architecture. Use the same Jacquard checkout as Pal,
C++20, libevent, SQLite 3.38+ and nlohmann_json development headers.

```bash
mapfile -t pins < <(sed -nE '/^PAL_NATIVE_JACQUARD_INCLUDE_DIR:PATH=/s/^/-D/p' build/native-release/CMakeCache.txt)
cmake -S providers/telegram/relay -B build/relay -DCMAKE_BUILD_TYPE=Release "${pins[@]}"
cmake --build build/relay
bash providers/telegram/relay/package.sh build/relay/telegram-relay build/relay-image
```

Use a fresh output directory. The Docker context includes the executable and
its Linux runtime libraries. Copy the context to a private server directory.
Set CADDY_NETWORK to the existing Caddy network. Create data/ writable only
by container UID 65532 and tenants.json readable only by that UID. Keep both
outside rootfs/. Generate two independent random values per tenant with
Python secrets.token_urlsafe(32). Example structure with placeholders

```json
{"pal":{"bot":"123456","secret":"WEBHOOK_SECRET","consumer":"CONSUMER_SECRET"}}
```

Run docker compose up -d --build. The container has no published port.
Insert Caddyfile.fragment with your exact domain into an existing route ahead
of catch-all handlers. Preserve the rest of the site configuration. Disable
request-body and credential logging including X-Telegram-Bot-Api-Secret-Token.
Validate and reload Caddy. An unauthenticated GET of
/telegram-relay/v1/pal/events must return 403. A second authenticated consumer
gets 409. A tenant is bound to its Bot ID on disk. Use a new ID and separate
secrets for a new Bot. Drain and recreate the relay to change the tenant list.

## Generate a tenant offline

Run `python3 tenant.py pal 123456 telegram_main https://example.org private`
from the relay package directory. Use the Bot's numeric ID from getMe.
The output directory must be new. Transfer only tenants.json to the server.
For another tenant, merge the new entry with the existing map and preserve
the original keys. Keep webhook.json local for provisioning and install
update-source.json in the local provider state directory.

## Switch an idle Bot

Make private files with mode 0600. Use the actual endpoint ID in the
Sidecar's PAL_PLUGIN_STATE/update-source.json, normally under
sidecars/channel.telegram in the selected runtime.

```json
{"mode":"webhook_relay","endpoint":"telegram_main","origin":"https://example.org","id":"pal","bot":"123456","consumer":"CONSUMER_SECRET"}
```

The local operator's webhook.json contains only origin, id, bot and secret.
Store the Bot Token in a separate owner-only file for provisioning.
Run these commands from the checkout. No token is passed in a command argument.

1. Check the current webhook with
   `python3 providers/telegram/relay/webhook.py inspect BOT_TOKEN_FILE webhook.json`.
   Confirm the correct Bot and no competing poller or webhook. Save the
   current configuration and installed package. Keep a local control socket.
2. Detach the idle endpoint and wait for the last polling receipt. Stop on
   busy or uncertain cleanup. Install the private source selection, then
   attach the endpoint and confirm the outbound stream on the server.
3. Run `python3 providers/telegram/relay/webhook.py enable BOT_TOKEN_FILE webhook.json`.
   Registration requests one connection and message and callback_query updates.
   Inspect the registration again after any transport failure. Never drop
   pending updates. No automatic mode switching takes place on disconnect.
4. Test a message from the paired account, the receipt reaction, an inline
   button and an attachment. Check Telegram's pending count, local delivery
   and the VPS queue separately.

## Reliability and rollback

POST webhook verifies the Telegram secret and commits one update to the
tenant database before HTTP 204. Delivery order is commit order. Repeated
update IDs are deduplicated until at least 48 hours after settlement.
SSE carries one in-flight update per tenant and a fresh receipt per offer.
Reconnection starts from the oldest unacknowledged item. Last-Event-ID
never deletes data. POST ack checks the current receipt and sequence.
SSE heartbeat interval is 25 seconds. The client reconnects after 75 seconds
of inactivity with bounded backoff.

The Sidecar journal records intent before local delivery and acceptance
after the negotiated Resident queue receipt (legacy peers only confirm a
drained Portal frame). The FF queues move owned write
jobs and completions between the curl owner and the journal writer. A
remembered acceptance only resends the ACK. An ambiguous delivery is held
for manual inspection and subsequent events proceed. Acceptance here does
not guarantee that the model completed or that a turn survived a crash.

Monitor each database using a read-only SQLite connection

```sql
SELECT count(*) AS total, count(done) AS settled, count(body) AS retained,
       coalesce(sum(held),0) AS uncertain FROM q;
SELECT seq, uid FROM q WHERE held=1;
```

An accepted ACK removes the body from the logical queue. Protect database
files, WAL and backups as private data. Held records count against the 4096
record and 64 MiB limits. Confirm their effects before resolving them. Stop
the consumer and Relay before manual repair. After verifying a specific
record, retire it with a guarded update setting done=unixepoch(), body=NULL,
held=0 for its exact seq, uid and held=1. Never replay an uncertain approval.
If a queue is full or storage fails the webhook refuses the update. Telegram
retries are finite. Monitor free space and failure counts.

For rollback run `python3 providers/telegram/relay/webhook.py disable BOT_TOKEN_FILE webhook.json`.
Keep SSE connected until the queue drains. Resolve held records. Detach when
idle, restore the previous selection or set {"mode":"long_polling"}, then
reattach. Verify polling and remove only unused Relay routes. Preserve the
journal and queue across restarts.

## Isolated tests

Build the loopback Sidecar using the native provider README, then run

```bash
PAL_TELEGRAM_LOOPBACK="$PWD/build/tg-poll/telegram-sidecar" \
PAL_NATIVE_MODEL_BUILD="$PWD/build/native-release" \
PAL_TELEGRAM_RELAY="$PWD/build/relay/telegram-relay" \
.venv/bin/python -m pytest -q tests/isolated_demo/developer/test_telegram_relay.py
```
