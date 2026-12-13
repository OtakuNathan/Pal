<p align="center">
  <img src="docs/assets/pal-avatar.png" alt="Pal" width="140"/>
</p>

# Pal

> A personal, long-running agent runtime. One Pal, one person.

Created and maintained by **Nathan Wu (OtakuNathan)**.

Pal runs as a service on your machine, stays available across channels, remembers
what matters, and acts through governed tools. Everyday requests stay in the
conversation; larger jobs can become durable Bunshin workflows with independent
verification and explicit delivery.

## Capabilities

### Conversation across channels

Talk through a local terminal, Telegram, a WebSocket bridge, or a connected
desktop avatar. Channels share the same Pal, memory and governance. Deterministic
controls let you interrupt work, reset context, review proposals and select models.

### Memory and continuity

Working history, recent context and pluggable long-term memory serve different
purposes. Compaction preserves continuity, encrypted recovery restores working
state after a restart, and searchable archives retain retired dialogue.

### Tools and integrations

Pal can read and edit files, run commands, search the web, operate a stateful
browser, inspect code through LSP, and use external MCP tools. Capabilities have
explicit contracts and are discovered from the live registry. Optional extensions
add shell sessions, remote execution and device-specific integrations.

### Durable delegation with Bunshin

Bunshin handles substantial work through persistent tasks, isolated workspaces,
independent verification and recoverable execution. Planned mode uses reviewed
contracts and a dependency graph; direct mode sends a settled repository task to
a Coder/Verifier pair. Families support software engineering, general work and
artifact-producing tasks such as lifestyle planning.

### Skills and scheduled work

Skills provide reusable procedure manuals. Proactive tasks support reminders,
recurring checks and scheduled work through Pal's normal governance. Results can
return to a configured channel or use an explicit silent destination.

### Extensions and self-maintenance

Plugins contribute capabilities, providers, presentation and sidecars through
explicit lifecycles. Pal can inspect its own runtime, diagnose failures and carry
out authorized maintenance. Plugin refresh and host restart have separate owners.

The [Pal Android repository](https://github.com/OtakuNathan/pal-android) owns the
phone APK, control SDK and both native plugins (`android_browser` and
`android_companion`). Its Android and Pal plugin components build and distribute
independently from one source repository.

## Design Philosophy

- **Make decisions explicit.** Configuration, permissions, task contracts and
  lifecycle operations should be visible and inspectable.
- **Put constraints in the structure.** Typed interfaces, ownership boundaries,
  admission rules and independent verification enforce rules beyond the prompt.
- **Match the machinery to the work.** Small requests use direct turns; durable
  delegation adds contracts, parallelism and review when the task benefits.
- **Design for interruption.** Models, tools, processes and networks can fail.
  Checkpoints, receipts and recovery states make those boundaries manageable.
- **Keep one accountable agent.** Channels and workers extend Pal's reach;
  user interaction and governance remain with Pal.

## Get Started

A release includes an installer and guided setup. Linux supports the full runtime
and sandboxed Bunshin workers; macOS supports the core runtime and LaunchAgent
registration. Windows is not currently supported.

[Install, configure and connect](docs/getting_started.md) ·
[What Pal is](docs/what_is_pal.md) ·
[Documentation index](docs/README.md)

### Native resident candidate

The transitional native wheel builds the C++20 Flux Foundry scheduling
kernel, Jacquard state topology and Portal adapter for isolated regression
tests. The independent executable is being completed under the
[native resident cutover plan](docs/native_resident_cutover_plan.md).
On this development tree, both `pal run` and `pal run --native-core` require
the independent `pal-native` executable in the CLI installation prefix.
Install the `NativeBootstrap` CMake component alongside the CLI. Missing or
incomplete installations fail before Python can construct a resident.
The retired `--python-core` option reports how to select a separate legacy
installation. Use a verified legacy recovery point before rollback.
Keep existing live runtimes on the stable legacy release until acceptance.
See the [standalone bootstrap guide](experiments/native_core/bootstrap/README.md)
for the candidate executable and the [Portal fixture guide](experiments/native_core/live/README.md)
for mixed-host regression tests.

For a local, platform-specific candidate, set `PAL_NATIVE_RELEASE_BUILD`
to the configured Release build directory and run `bash scripts/build_package.sh`.
Use the same Python ABI as the build. The resulting
`dist/pal_v2-install-bundle.tar.gz` includes the CLI wheel, channel providers,
the independent executable and its matching shared libraries. Extract the
whole archive. The installer checks file hashes, platform, Python ABI and
the executable before replacing a virtual environment. The hashes detect
accidental changes. Use a trusted archive.

For a private native bundle, optionally set `PAL_NATIVE_RELEASE_WHEELS`
to a dedicated directory containing only the reviewed dependency wheels
for this platform. Each wheel is a required direct pip input. The bundle
records their SHA-256 hashes, checks the complete set before stopping
a service and verifies pip installation receipts in the new environment.
Other dependencies still use the configured resolver. Keep private builds
out of public releases. See the [private Memcheck recipe](docs/native_plugin_memcheck.md).

Without `PAL_NATIVE_RELEASE_BUILD` the build remains wheel-only and needs a separate
`NativeBootstrap` install. The transitional `PAL_BUILD_NATIVE=1` wheel is
reserved for differential testing. Packaging does not activate a service.

## Explore the Documentation

| Topic | Guide |
| --- | --- |
| Runtime architecture and ownership | [Runtime stack](docs/pal_runtime_stack.md) |
| Tools, discovery and execution | [Tool surface](docs/pal_tool_surface.md) |
| Delegation and verified delivery | [Bunshin workflows](docs/bunshin_contract_orchestration.md) · [Direct mode](docs/bunshin_direct_mode.md) |
| Memory and recovery | [Memory contract](docs/pal_memory_contract.md) |
| Channels and interaction | [Channel contract](docs/pal_channel_contract.md) |
| Models, transports and hooks | [LLM contract](docs/pal_llm_contract.md) |
| Plugins and packages | [Package installation](docs/pal_package_installation.md) |
| Development and validation | [Developer guide](docs/development.md) · [Formal checks](spec/README.md) |

## License

Pal is open source under the [MIT License](LICENSE).
