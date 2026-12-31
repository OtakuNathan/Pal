"""Language edge for a physically installed, explicitly admitted channel package.

The Native owner has selected an endpoint, provider/version, and exact
adapter declaration before calling this module. Only the package's fixed
native_physical.py contribution is loaded. No legacy ChannelRuntime,
provider manager, plugin lifecycle or model/tool dispatch is constructed.
"""
from __future__ import annotations

from collections.abc import Awaitable, Callable
from dataclasses import dataclass
import hashlib
import json
from importlib import util
import logging
from pathlib import Path
import re
import sys
import tomllib
from types import ModuleType

from pal.plugins.native_imports import ChannelPackageImports
from pal.channel.native_data import Row
from pal.channel.native_physical_provider import (
    CommandMenu, PeerCall, PhysicalProvider, PhysicalProviderRegistry, PhysicalRegistration, QueueOpening,
)
from pal.channel.native_physical_queue import NativeCacheNotice, NativeInput, NativePresentation, NativeReceipt, NativeTaskNotice

_MODULE = "pal.channel.native_installed_provider"
_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z")
_MAX_MANIFEST = 1024 * 1024


@dataclass(slots=True)
class _Package:
    directory: Path
    imports: ChannelPackageImports
    registration: PhysicalRegistration
    registry: PhysicalProviderRegistry


_packages: dict[str, _Package] = {}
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


def _load_package(directory: Path, provider: str, version: str, kinds: tuple[str, ...], generation: str) -> _Package:
    source = directory / "native_physical.py"
    if source.is_symlink() or not source.is_file():
        raise ValueError("physical package contribution absent")
    # Provider modules have an isolated package namespace: in particular,
    # the installed Telegram package must not shadow python-telegram-bot.
    key = hashlib.sha256(f"{directory}\0{version}\0{generation}".encode()).hexdigest()
    package_name = f"_pal_native_channel_package_{key}"
    package = ModuleType(package_name)
    package.__package__ = package_name
    package.__path__ = [str(directory)]
    package.__spec__ = util.spec_from_loader(package_name, loader=None, is_package=True)
    scope = ChannelPackageImports(package_name)
    try:
        sys.modules[package_name] = package
        module = scope.load_contribution(str(source))
        registration = module.native_registration()
        if (not isinstance(registration, PhysicalRegistration)
                or registration.provider != provider or registration.version != version
                or registration.kinds != kinds):
            raise ValueError("physical package registration differs from declaration")
        return _Package(directory, scope, registration, PhysicalProviderRegistry((registration,)))
    except BaseException:
        scope.release()
        raise


def refresh_channel_menu(generation: str, menu: CommandMenu) -> int:
    try:
        package = _packages.get(generation)
        return -1 if package is None else package.registry.refresh_menu(menu)
    except Exception as error:
        logging.getLogger(__name__).error("Channel menu refresh failed (%s)", type(error).__name__)
        return -1


def release_channel_generation(generation: str) -> int:
    """Only the native factory retires code after joining its exact mounts."""
    try:
        package = _packages.get(generation)
        if package is None:
            return 0
        if any(attempt is package for attempt in _attempts.values()):
            return 1
        package.imports.release()
        del _packages[generation]
        return 0
    except Exception as error:
        logging.getLogger(__name__).error("Channel generation release failed (%s)", type(error).__name__)
        return 1


def open_channel_generation(
    root: str, endpoint: str, kind: str, provider: str, version: str, ticket: str,
    command_menu: CommandMenu, generation: str, *, package_root: Path | None = None, endpoint_record: Row | None = None, peer_call: PeerCall | None = None,
    bindings: tuple[tuple[str, str], ...] = (), selection_ack: bool = False,
) -> QueueOpening:
    global _last_ticket
    try:
        digits = ticket.removeprefix("physical-")
        if digits == ticket or not 1 <= len(digits) <= 20 or not digits.isascii() or not digits.isdecimal():
            return -1
        number = int(digits)
        if str(number) != digits or not _last_ticket < number < 1 << 64:
            return -1
        _last_ticket = number
        base = Path(root).resolve(strict=True)
        directory = _exact_directory(base, provider) if package_root is None else package_root
        kinds = _manifest(directory, provider, version)
        if kind not in kinds:
            return -1
        package = _packages.get(generation)
        if package is None:
            if generation != ticket:
                return -1
            package = _load_package(directory, provider, version, kinds, generation)
            _packages[generation] = package
        elif (package.directory != directory or package.registration.provider != provider
              or package.registration.version != version or package.registration.kinds != kinds):
            return -1
        # Keep even a failed attempted mount until its exact physical
        # cleanup receipt. The physical registry owns all actual instances.
        _attempts[ticket] = package
        return package.registry.open_queue(str(base), endpoint, kind, provider, version, ticket, command_menu, endpoint_record=endpoint_record,
                                           peer_call=peer_call, bindings=bindings, selection_ack=selection_ack)
    except Exception as error:
        logging.getLogger(__name__).error("Installed physical provider refused: %s", type(error).__name__)
        return -1


async def visit_channels(callback: Callable[[PhysicalProvider], Awaitable[bytes]]) -> list[bytes]:
    """Private to this channel process. Tickets cannot be supplied by another plugin."""
    return [await package.registry.visit(ticket, callback) for ticket, package in tuple(_attempts.items())]


def channel_echo_fd(ticket: str) -> int:
    """Return the optional write endpoint for this exact physical generation."""
    package = _attempts.get(ticket)
    return -2 if package is None else package.registry.echo_fd(ticket)


def channel_tool_activity(ticket: str) -> int:
    """Negotiate detailed activity once, for this physical generation only."""
    package = _attempts.get(ticket)
    return -1 if package is None else package.registry.tool_activity(ticket)


def current_turn_final_only(ticket: str) -> bool:
    return _attempts[ticket].registry.current_turn_final_only(ticket)


def channel_auth_fields(ticket: str) -> str:
    """Return names only for the exact physical instance. Missing tickets fail closed."""
    try:
        package = _attempts.get(ticket)
        fields = None if package is None else package.registry.auth_fields(ticket)
        return "" if fields is None else json.dumps(fields, separators=(",", ":"))
    except Exception as error:
        logging.getLogger(__name__).error("Channel auth fields failed (%s)", type(error).__name__)
        return ""


def accepts_selection_ack(ticket: str) -> bool:
    return _attempts[ticket].registry.accepts_selection_ack(ticket)


def accept_selection(ticket: str, request: str, token: int) -> bool:
    return _attempts[ticket].registry.accept_selection(ticket, request, token)


def pull_event(ticket: str) -> dict[str, NativeReceipt | NativeInput | str | None] | None:
    """Transfer one item. A failed physical lane must close its ingress stream."""
    registry = _attempts[ticket].registry
    if ack := registry.take_receipt(ticket):
        return {"receipt": ack}
    if item := registry.take_input(ticket):
        return {"input": item, "target": registry.route_snapshot(ticket, (item[1], item[2]))}
    return None


def take_input(ticket: str) -> NativeInput | None:
    try:
        package = _attempts.get(ticket)
        return None if package is None else package.registry.take_input(ticket)
    except Exception as error:
        logging.getLogger(__name__).error("Channel take_input failed (%s)", type(error).__name__)
        return None


def route_snapshot(ticket: str, key: tuple[str, int] | tuple[str, int, bool]) -> str | None:
    try:
        package = _attempts.get(ticket)
        return None if package is None else package.registry.route_snapshot(ticket, key)
    except Exception as error:
        logging.getLogger(__name__).error("Channel route_snapshot failed (%s)", type(error).__name__)
        return None


def submit(ticket: str, presentation: NativePresentation) -> int:
    try:
        package = _attempts.get(ticket)
        return -1 if package is None else package.registry.submit(ticket, presentation)
    except Exception as error:
        logging.getLogger(__name__).error("Channel submit failed (%s)", type(error).__name__)
        return -1


def submit_task_notice(ticket: str, notice: NativeTaskNotice) -> int:
    try:
        package = _attempts.get(ticket)
        return -1 if package is None else package.registry.submit_task_notice(ticket, notice)
    except Exception as error:
        logging.getLogger(__name__).error("Channel submit_task_notice failed (%s)", type(error).__name__)
        return -1


def submit_sleep_notice(ticket: str, notice: tuple[int, str, str]) -> int:
    try:
        package = _attempts.get(ticket)
        return -1 if package is None else package.registry.submit_sleep_notice(ticket, notice)
    except Exception as error:
        logging.getLogger(__name__).error("Channel submit_sleep_notice failed (%s)", type(error).__name__)
        return -1


def submit_cache_notice(ticket: str, notice: NativeCacheNotice) -> int:
    try:
        package = _attempts.get(ticket)
        return -1 if package is None else package.registry.submit_cache_notice(ticket, notice)
    except Exception as error:
        logging.getLogger(__name__).error("Channel submit_cache_notice failed (%s)", type(error).__name__)
        return -1


def take_receipt(ticket: str) -> NativeReceipt | None:
    try:
        package = _attempts.get(ticket)
        return None if package is None else package.registry.take_receipt(ticket)
    except Exception as error:
        logging.getLogger(__name__).error("Channel take_receipt failed (%s)", type(error).__name__)
        return None


def fence_channel_queue(ticket: str, pause: int) -> int:
    try:
        package = _attempts.get(ticket)
        if package is None or type(pause) is not int or pause not in (0, 1):
            return -1
        return package.registry.fence(ticket, bool(pause))
    except Exception as error:
        logging.getLogger(__name__).error("Channel fence failed (%s)", type(error).__name__)
        return -1


def close_queue(ticket: str) -> int:
    try:
        package = _attempts.get(ticket)
        if package is None:
            return 0
        receipt = package.registry.close_queue(ticket)
        if receipt == 0:
            del _attempts[ticket]
        return receipt
    except Exception as error:
        logging.getLogger(__name__).error("Channel close_queue failed (%s)", type(error).__name__)
        return 1
