"""Cold composition for tools eval and the private mixed-host fixtures."""
from __future__ import annotations

import shutil
from pathlib import Path

from pal.bootstrap import StubRuntimeHandle, compose_runtime
from pal.channel import ChannelEndpointRepository
from pal.channel.native_data import NativeChannelEndpointRepository
from pal.wizard.runtime import DEFAULT_DB_FILENAME, DEFAULT_PAL_ENTRYPOINT, ensure_recovery_socket_channel
from pal.wizard import PalRegistration, WizardService


def _ensure_plugin_layout(runtime_root: Path, wizard: WizardService, registration: PalRegistration) -> None:
    builtin_dir = runtime_root / "plugins" / "_builtin"
    community_dir = runtime_root / "plugins" / "community"
    old_plugins = runtime_root / "plugins"

    # Upgrade: if flat plugins/ exists without _builtin/community subdirs
    if old_plugins.exists() and not builtin_dir.exists():
        community_dir.mkdir(parents=True, exist_ok=True)
        for item in list(old_plugins.iterdir()):
            if item.is_dir() and item.name not in ("_builtin", "community"):
                target = community_dir / item.name
                if not target.exists():
                    shutil.move(str(item), str(target))

    # Always sync source builtin manifests into runtime_root/plugins/_builtin.
    # This makes newly added first-party plugins appear in existing runtimes
    # without treating plugin-owned config directories as plugin bundles.
    wizard.provision_builtin_plugins(registration)


def open_runtime(runtime_root: Path, *, native_core: bool = False) -> StubRuntimeHandle:
    startup = None
    native_channel_data: NativeChannelEndpointRepository | None = None
    if native_core:
        from pal.bootstrap.native_startup import NativeStartupSelection
        startup = NativeStartupSelection.select(runtime_root)
    wizard = WizardService()
    db_path = runtime_root / DEFAULT_DB_FILENAME
    if db_path.exists():
        registration = wizard.provision_runtime(
            display_name="PalV2",
            runtime_root=runtime_root,
            db_filename=DEFAULT_DB_FILENAME,
            pal_entrypoint=DEFAULT_PAL_ENTRYPOINT,
        )
        database = wizard.create_database(registration)
        _ensure_plugin_layout(runtime_root, wizard, registration)
        if startup is not None:
            native_channel_data = startup.passive.channel_data_factory(registration.runtime.db_path)
        channel_repository = native_channel_data if native_channel_data is not None else ChannelEndpointRepository()
        had_channel_endpoints = bool(channel_repository.list_all())
        ensure_recovery_socket_channel(channel_repository, runtime_root)
        if not had_channel_endpoints:
            if native_channel_data is None:
                wizard.seed_defaults(registration)
            else:
                wizard.seed_defaults(registration, channel_repository=native_channel_data)
    elif startup is not None:
        registration = wizard.provision_runtime(
            display_name="PalV2 Stub", runtime_root=runtime_root,
            db_filename=DEFAULT_DB_FILENAME, pal_entrypoint=DEFAULT_PAL_ENTRYPOINT,
        )
        database = wizard.create_database(registration)
        native_channel_data = startup.passive.channel_data_factory(registration.runtime.db_path)
        wizard.seed_defaults(registration, channel_repository=native_channel_data)
    else:
        provisioned = wizard.provision_stub_runtime(runtime_root)
        registration = provisioned.registration
        database = provisioned.database
    return compose_runtime(
        wizard=wizard,
        registration=registration,
        database=database,
        native_core=native_core,
        _native_startup=startup,
        _native_channel_data=native_channel_data,
    )
