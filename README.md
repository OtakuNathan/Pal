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

**`main` runs the [C++20 resident](src/).** The
[`legacy` branch](https://github.com/OtakuNathan/Pal/tree/legacy) is frozen at
[`27874658`](https://github.com/OtakuNathan/Pal/commit/27874658) with the original
Python resident. Building and running `main` requires only this checkout and
its build dependencies. If you already run Pal, read the
[upgrade notes](#upgrading-from-the-python-runtime) before switching.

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

## Inside the native core

`pal run` launches `pal-native` from the same installation. The C++ resident
owns the event loop, conversation history, model requests, tool dispatch
and checkpoint recovery. The installed resident runs without an embedded
Python interpreter. Python still powers the CLI and many plugins. The native
Plugin Hub launches each provider in its own process and routes typed Portal
requests. See [provider configuration, isolation and offline migration](docs/native_sidecar_migration.md)
and [replacing execution tools](docs/native_plugin_switch.md).

| Start here | What it owns |
| --- | --- |
| [Bootstrap](src/bootstrap/) and [kernel](src/kernel/) | Startup, mailbox, turn scheduling and cancellation at safe boundaries |
| [History](src/history/) | Frozen conversation prefixes, active messages and incremental updates |
| [Model service](src/model/) | Loadable protocol codecs, endpoint strategies and model hooks |
| [Execution](src/execution/) | Tool dispatch and authorization |
| [Channels](src/channel/) | Resident channel endpoints and the language boundary |
| [Python package](python/pal/) | CLI, provisioning, plugin adapters and Python services |

Flux Foundry schedules asynchronous work. Portal defines typed service
boundaries. Lease expresses access rights, and Jacquard generates state
machines checked with TLA+ and TLC. See the [model development guide](docs/native_model_development.md)
and [migration and verification record](docs/native_resident_cutover_progress.md).

### Source layout

Use `cmake -S src` for native builds. Install the Python package from the
repository root with `python -m pip install -e '.[test]'`. Source-only Python
commands use `PYTHONPATH=python:.`. Reconfigure existing native builds in a
fresh build directory after moving to this layout.

[Development tools](scripts/native/) contain generators, benchmarks and formal
checks. [Comparison adapters](tests/native_support/) and
[historical host fixtures](tests/legacy_host/) are test inputs. Only explicit
differential runs need a separate pinned oracle checkout.

## Get Started

### New installation

Use a trusted native bundle that matches your operating system, CPU and
Python ABI. It includes the CLI wheel, channel providers, the executable
and its shared libraries. Extract the bundle and run the installer for
guided setup.

```bash
tar -xzf pal_v2-install-bundle.tar.gz
./install-pal.sh
```

The native release rehearsal used Linux x86-64. Sandboxed Bunshin workers
on Linux require `bubblewrap`. Windows is unsupported. Check the
[installation guide](docs/getting_started.md) for prerequisites and
[connection options](docs/pal_channel_contract.md).

### Upgrading from the Python runtime

Keep your working installation and a complete offline backup. Rehearse
the migration on a separate copy before connecting any live channels.
Check endpoint bindings and retained conversation history together.
An existing replay or thinking-level pin can prevent a model from being
bound until the conversation has been compacted.

- Follow the [first binding and checkpoint migration guide](docs/native_model_development.md#为旧端点首次绑定原生模型).
- To return to Python after new turns, follow the
  [offline recovery procedure](docs/native_model_development.md#离线恢复演练).
  The original snapshot alone lacks those turns.

Both `pal run` and `pal run --native-core` require the native executable.
There is no automatic fallback. Run the Python version from a separate
`legacy` installation.

### Upgrading an earlier native installation

If your installation uses a `modules` list in `native_tool_providers.json`,
rehearse the [offline split and rollback](docs/native_sidecar_migration.md#offline-database-preparation)
before switching. Keep matching package versions for both installations.
The current plugin contract is `pal.sidecar.v1`.

### Building a native bundle

Follow the [bootstrap guide](src/bootstrap/README.md)
to configure a full Release build with the resident and plugin adapters.
The packager builds the `pal-native-bundle` target incrementally from the
configured `build/native-release` directory. Set `PAL_NATIVE_RELEASE_BUILD`
to use another configured build from this checkout. Use a matching Python
ABI with pip, setuptools and wheel available.

```bash
bash scripts/build_package.sh
```

The resulting archive is `dist/pal_v2-install-bundle.tar.gz`, alongside the
unpacked `dist/install_bundle/` tree and `dist/install-pal.sh`. Its installer
checks the component hashes, platform and ABI before replacing a virtual
environment. For a separate CMake installation, use the
[`NativeBootstrap` component](src/bootstrap/README.md#explicit-native-installation-component)
in the CLI prefix.

Install directly from this checkout with `./dist/install-pal.sh`, or extract
`dist/pal_v2-install-bundle.tar.gz` on a matching host and run `./install-pal.sh`.

For a private native bundle, optionally set `PAL_NATIVE_RELEASE_WHEELS`
to a dedicated directory containing only the reviewed dependency wheels
for this platform. Each wheel is a required direct pip input. The bundle
records their SHA-256 hashes, checks the complete set before stopping
a service and verifies pip installation receipts in the new environment.
Other dependencies still use the configured resolver. Keep private builds
out of public releases. See the [private Memcheck recipe](docs/native_plugin_memcheck.md).

The Python wheel alone requires a separate matching `NativeBootstrap` install.
For Python packaging work, `bash scripts/build_package.sh --wheel-only` writes
wheels to `dist/wheel-only/` and leaves the complete release untouched. Unset
native release inputs for that mode. The transitional `PAL_BUILD_NATIVE=1`
wheel is reserved for differential testing. Packaging does not activate a
service.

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
