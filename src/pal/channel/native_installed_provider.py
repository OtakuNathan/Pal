"""Language edge for a physically installed, explicitly admitted channel package.

The Native owner has selected an endpoint, provider/version, and exact
adapter declaration before calling this module. Only the package's fixed
native_physical.py contribution is loaded. No legacy ChannelRuntime,
provider manager, plugin lifecycle or model/tool dispatch is constructed.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import importlib.util
import logging
from pathlib import Path
import re
import sys
import tomllib
from types import ModuleType

from pal.channel.native_physical_provider import CommandMenu, PhysicalProviderRegistry, PhysicalRegistration, QueueOpening
from pal.channel.native_physical_queue import NativeCacheNotice, NativeInput, NativePresentation, NativeReceipt, NativeTaskNotice

_MODULE = "pal.channel.native_installed_provider"
_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z")
_MAX_MANIFEST = 1024 * 1024


@dataclass(slots=True)
class _Package:
    registration: PhysicalRegistration
    registry: PhysicalProviderRegistry


_packages: dict[tuple[Path, str, str], _Package] = {}
_attempts: dict[str, _Package] = {}
_last_ticket = 0


def _exact_directory(root: Path, provider: str) -> Path:
    # The package installer publishes exactly this directory. No executable
    # entrypoint or package path from the manifest is interpreted here.
    if _ID.fullmatch(provider) is None:
        raise ValueError("invalid physical package identity")
    directory = root
    for leaf in ("channel", "providers", provider):
        directory = directory / leaf
        if directory.is_symlink() or not directory.is_dir():
            raise ValueError("physical package directory is absent")
    return directory


def _manifest(directory: Path, provider: str, version: str) -> tuple[str, ...]:
    manifest = directory / "provider.toml"
    if manifest.is_symlink() or not manifest.is_file():
        raise ValueError("physical package manifest absent")
    with manifest.open("rb") as stream:
        raw = stream.read(_MAX_MANIFEST + 1)
    if len(raw) > _MAX_MANIFEST:
        raise ValueError("physical package manifest too large")
    payload = tomllib.loads(raw.decode("utf-8"))
    native = payload.get("native_physical")
    if (
        payload.get("provider_id") != provider or payload.get("version") != version
        or payload.get("enabled", payload.get("enabled_by_default", True)) is not True
        or not isinstance(native, dict) or set(native) != {"module", "endpoint_types"}
        or native["module"] != _MODULE
    ):
        raise ValueError("physical package declaration differs")
    kinds = native["endpoint_types"]
    if (not isinstance(kinds, list) or not 0 < len(kinds) <= 64
            or any(not isinstance(item, str) or _ID.fullmatch(item) is None or item in ("socket", "null") for item in kinds)
            or len(set(kinds)) != len(kinds)):
        raise ValueError("invalid physical package channel declaration")
    return tuple(kinds)


def _load_package(directory: Path, provider: str, version: str, kinds: tuple[str, ...]) -> _Package:
    source = directory / "native_physical.py"
    if source.is_symlink() or not source.is_file():
        raise ValueError("physical package contribution absent")
    # Provider modules have an isolated package namespace: in particular,
    # the installed Telegram package must not shadow python-telegram-bot.
    key = hashlib.sha256(f"{directory}\0{version}".encode()).hexdigest()
    package_name = f"_pal_native_channel_package_{key}"
    name = f"{package_name}.native_physical"
    if package_name in sys.modules or name in sys.modules:
        raise RuntimeError("physical package namespace already owned")
    package = ModuleType(package_name)
    package.__package__ = package_name
    package.__path__ = [str(directory)]
    package.__spec__ = importlib.util.spec_from_loader(package_name, loader=None, is_package=True)
    spec = importlib.util.spec_from_file_location(name, source)
    if spec is None or spec.loader is None:
        raise ImportError("physical package contribution cannot be loaded")
    module = importlib.util.module_from_spec(spec)
    sys.modules[package_name] = package
    sys.modules[name] = module
    try:
        spec.loader.exec_module(module)
        registration = module.native_registration()
        if (not isinstance(registration, PhysicalRegistration)
                or registration.provider != provider or registration.version != version
                or registration.kinds != kinds):
            raise ValueError("physical package registration differs from declaration")
        return _Package(registration, PhysicalProviderRegistry((registration,)))
    except BaseException:
        # Only this not-yet-published package's isolated namespace may be
        # withdrawn. Registration itself must be a side-effect-free declaration.
        for imported in tuple(sys.modules):
            if imported == package_name or imported.startswith(package_name + "."):
                del sys.modules[imported]
        raise


def open_queue(root: str, endpoint: str, kind: str, provider: str, version: str, ticket: str, command_menu: CommandMenu = ()) -> QueueOpening:
    global _last_ticket
    digits = ticket.removeprefix("physical-")
    if digits == ticket or not 1 <= len(digits) <= 20 or not digits.isascii() or not digits.isdecimal():
        return -1
    number = int(digits)
    if str(number) != digits or not _last_ticket < number < 1 << 64:
        return -1
    _last_ticket = number
    try:
        base = Path(root).resolve(strict=True)
        directory = _exact_directory(base, provider)
        kinds = _manifest(directory, provider, version)
        if kind not in kinds:
            return -1
        key = (base, provider, version)
        package = _packages.get(key)
        if package is None:
            package = _load_package(directory, provider, version, kinds)
            _packages[key] = package
        elif package.registration.kinds != kinds:
            return -1
        # Keep even a failed attempted mount until its exact physical
        # cleanup receipt. The physical registry owns all actual instances.
        _attempts[ticket] = package
        return package.registry.open_queue(str(base), endpoint, kind, provider, version, ticket, command_menu)
    except Exception as error:
        logging.getLogger(__name__).error("Installed physical provider refused: %s", type(error).__name__)
        return -1


def take_input(ticket: str) -> NativeInput | None:
    return _attempts[ticket].registry.take_input(ticket)


def route_snapshot(ticket: str, key: tuple[str, int] | tuple[str, int, bool]) -> str | None:
    package = _attempts.get(ticket)
    return None if package is None else package.registry.route_snapshot(ticket, key)


def submit(ticket: str, presentation: NativePresentation) -> int:
    package = _attempts.get(ticket)
    return -1 if package is None else package.registry.submit(ticket, presentation)


def submit_task_notice(ticket: str, notice: NativeTaskNotice) -> int:
    package = _attempts.get(ticket)
    return -1 if package is None else package.registry.submit_task_notice(ticket, notice)


def submit_sleep_notice(ticket: str, notice: tuple[int, str, str]) -> int:
    package = _attempts.get(ticket)
    return -1 if package is None else package.registry.submit_sleep_notice(ticket, notice)


def submit_cache_notice(ticket: str, notice: NativeCacheNotice) -> int:
    package = _attempts.get(ticket)
    return -1 if package is None else package.registry.submit_cache_notice(ticket, notice)


def take_receipt(ticket: str) -> NativeReceipt | None:
    return _attempts[ticket].registry.take_receipt(ticket)


def close_queue(ticket: str) -> int:
    package = _attempts.get(ticket)
    if package is None:
        return 0
    receipt = package.registry.close_queue(ticket)
    if receipt == 0:
        del _attempts[ticket]
    return receipt
