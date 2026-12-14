# cache_reminder

Owns prompt-cache reminder policy, transient reminder state, cards, button
handlers and configuration. The first-party `cache_reminder` plugin is enabled
by default and can be detached, disabled or reloaded through PluginHost. PalCore
has no dependency on this package and works without the plugin.

LLM publishes cache facts through `LLMService` and persisted settings through
`LLM_SETTINGS`. The plugin observes those ports once and uses `CORE_CONTROL` for
lifecycle notifications, timers, queries, delivery and context-change leases.
Its persistent configuration reads one coherent four-key snapshot. On
the Native settings owner, a closed cache configuration Portal operation
validates the complete patch and projects actual before/after values
inside C++, sharing the policy with the independent offline CLI. The
existing Model lane owns the SQLite transaction; Python only converts
the typed receipt and consumes it for timer changes. The independent
portable settings owner retains its own reference projection. Timer and
card behavior remains plugin-owned.

A settled user turn registers two independent timer events: one to show the
reminder, another to withdraw it at expiry. The Core main loop executes the
callbacks; this component creates no timer tasks. User activity invalidates the
pair. A busy notice may register a bounded retry before the fixed expiry.
Disabling cancels pending reminders; unloading cancels even already queued timer
events, withdraws callbacks/configuration operations, and closes active cards.

The plugin registers its own compact, dismiss and disable actions. Every action
performs its effect and delivers its reply through Core. Core knows no reminder
button names, cache epochs or reminder settings. Claiming a notice and acquiring
context-change admission happen together under Core's coordination lock.

Confirmed warm-cache compaction requests at most three attempts with an
LLM-owned cache eligibility guard. Expired or replaced anchors never silently
become cold requests. An estimated reminder requests ordinary manual compaction
and makes no promise about cache reuse. LLM executes compaction; Memory owns the
captured history and installation.

`ModuleHandle.configuration_handlers` publishes `cache_reminder.inspect` and
`cache_reminder.configure` through the generic resident configuration router.
The user-facing CLI remains `pal core cache-reminder show/configure`. Online
configuration requires the plugin; offline configuration preserves existing keys
and reports activation on the next start. Timer state is process-local.

The optional `keep-alive` policy reuses the same timer scope. It admits at most
one cancellable asynchronous LLM heartbeat per idle deadline, and hands the
terminal compact to the existing context-change lease. LLM owns frozen wire
requests, renewal evidence, and economic decisions; the plugin never interprets
provider payloads. Switching policy cancels the previous timer generation and
withdraws its card, then re-evaluates the same live anchor without resetting
the cache lifetime. Each notice has a separate identity even for the same
anchor, so a late delivery or button from an old policy cannot affect the new
notice. Fallback notices explicitly say why keep-alive stopped instead of
appearing to be a normal reminder from the previous policy. `/cache_policy`
opens a control-panel menu and shows both
policies' behavior and the selected mode. Buttons use the generic command
dispatch path and update the same panel. `/cache_policy [reminder|keep-alive]`
also changes the persisted policy; the default remains `reminder`.
