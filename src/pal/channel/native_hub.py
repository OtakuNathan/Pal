"""Portal facade for the native endpoint hub lifecycle and exact publication receipt."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.channel.lifecycle import (
    EndpointHubAction,
    EndpointHubInvariantError,
    EndpointHubSnapshot,
    EndpointHubState,
)

_STATES = tuple(EndpointHubState)
_ACTIONS = tuple(EndpointHubAction)
HubValue = tuple[int, bool, bool, bool, bool]
HubReceipt = tuple[int, HubValue, int]


class _HubPort(Protocol):
    def read(self) -> HubReceipt: ...
    def prepare(self, value: tuple[int, bool]) -> HubReceipt: ...
    def commit(self, value: tuple[int, bool]) -> HubReceipt: ...
    def abort(self, value: tuple[int, bool]) -> HubReceipt: ...


class _HubModule(Protocol):
    def ChannelHubLifecycle(self, version: int) -> _HubPort: ...
    def reduce_channel_hub(self, value: tuple[HubValue, int, bool]) -> HubReceipt: ...


HubFactory = Callable[[int], _HubPort]


def _bind_hub_factory(module: object) -> HubFactory:
    native = cast(_HubModule, module)
    return bind_native_factory(lambda: ((), native.ChannelHubLifecycle), (),
                               "native endpoint hub owner contract unavailable")


def encode_snapshot(snapshot: EndpointHubSnapshot) -> HubValue:
    return (_STATES.index(snapshot.state), snapshot.physical_present, snapshot.transport_present,
            snapshot.published, snapshot.publish_when_ready)


def _check_code(code: int) -> None:
    if code != 0:
        message = {
            1: "invalid endpoint hub snapshot",
            2: "illegal endpoint hub transition",
            3: "endpoint hub publication already pending",
            4: "endpoint hub publication receipt is stale",
            5: "native endpoint hub owner unavailable",
            6: "native endpoint hub operation from a foreign owner",
        }.get(code, "unknown native endpoint hub failure")
        raise EndpointHubInvariantError(f"{message} (code={code})")


def _decode(receipt: HubReceipt) -> tuple[EndpointHubSnapshot, int]:
    code, value, ticket = receipt
    _check_code(code)
    state, physical, transport, published, intent = value
    if not 0 <= state < len(_STATES):
        raise EndpointHubInvariantError("native endpoint hub returned an unknown state")
    return EndpointHubSnapshot(_STATES[state], physical, transport, published, intent), ticket


def _action_index(action: EndpointHubAction | str) -> int:
    try:
        return _ACTIONS.index(EndpointHubAction(action))
    except ValueError as exc:
        raise EndpointHubInvariantError(f"unknown endpoint hub action: {action}") from exc


def reduce_native_endpoint_hub(module: object, source: EndpointHubSnapshot, action: EndpointHubAction | str,
                               *, buffer_empty: bool) -> EndpointHubSnapshot:
    """Detached native reducer observation; used for exhaustive legacy parity."""
    native = cast(_HubModule, module)
    snapshot, ticket = _decode(native.reduce_channel_hub((encode_snapshot(source), _action_index(action), buffer_empty)))
    if ticket:
        raise EndpointHubInvariantError("detached hub reducer returned a publication ticket")
    return snapshot


class NativeEndpointHubLifecycle:
    """The native owner retains committed/candidate snapshots; no Python reducer."""

    def __init__(self, module: object, *, _factory: HubFactory | None = None) -> None:
        factory = _bind_hub_factory(module) if _factory is None else _factory
        self._owner = factory(1)
        self._ticket = 0
        self._prior: EndpointHubSnapshot | None = None

    def read(self) -> EndpointHubSnapshot:
        snapshot, ticket = _decode(self._owner.read())
        if ticket != self._ticket:
            raise EndpointHubInvariantError("native endpoint hub publication receipt changed")
        return snapshot

    def apply(self, action: EndpointHubAction | str, *, buffer_empty: bool,
              provisional: bool) -> EndpointHubSnapshot:
        before = self.read()
        snapshot, ticket = _decode(self._owner.prepare((_action_index(action), buffer_empty)))
        if not ticket:
            raise EndpointHubInvariantError("native endpoint hub prepare omitted a ticket")
        self._ticket, self._prior = ticket, before
        return snapshot if provisional else self.commit(buffer_empty=buffer_empty)

    def commit(self, *, buffer_empty: bool) -> EndpointHubSnapshot:
        if not self._ticket:
            return self.read()
        snapshot, ticket = _decode(self._owner.commit((self._ticket, buffer_empty)))
        if ticket:
            raise EndpointHubInvariantError("native endpoint hub commit left a pending ticket")
        self._ticket, self._prior = 0, None
        return snapshot

    def abort(self, before: EndpointHubSnapshot, *, buffer_empty: bool) -> EndpointHubSnapshot:
        if not self._ticket or before != self._prior:
            raise EndpointHubInvariantError("native endpoint hub rollback has no exact publication receipt")
        snapshot, ticket = _decode(self._owner.abort((self._ticket, buffer_empty)))
        if ticket or snapshot != before:
            raise EndpointHubInvariantError("native endpoint hub rollback receipt changed")
        self._ticket, self._prior = 0, None
        return snapshot


def native_endpoint_hub_factory(module: object) -> Callable[[], NativeEndpointHubLifecycle]:
    factory = _bind_hub_factory(module)
    native = cast(_HubModule, module)
    bind_native_factory(lambda: ((), native.reduce_channel_hub), (), "native endpoint hub owner contract unavailable")
    return lambda: NativeEndpointHubLifecycle(module, _factory=factory)


# The physical catalogue holds only native identity/lifecycle facts. The
# Python runtime retains the actual provider callback and payload adapters.
HubPin = tuple[str, int]
HubRow = tuple[HubPin, str, str, str, HubValue, int, int, str]
DirectoryReceipt = tuple[int, HubRow | None, bool]


@dataclass(frozen=True)
class NativeHubRow:
    pin: HubPin
    provider_id: str
    channel_kind: str
    binding_key: str
    snapshot: EndpointHubSnapshot
    ticket: int
    transition_epoch: int
    last_error: str


class _DirectoryPort(Protocol):
    def ensure(self, value: tuple[str, str, str, str]) -> DirectoryReceipt: ...
    def lookup(self, value: str) -> DirectoryReceipt: ...
    def read(self, value: HubPin) -> DirectoryReceipt: ...
    def list(self, published: bool) -> tuple[int, list[HubRow], HubPin | None]: ...
    def prepare(self, value: tuple[HubPin, tuple[int, bool]]) -> DirectoryReceipt: ...
    def commit(self, value: tuple[HubPin, tuple[int, bool]]) -> DirectoryReceipt: ...
    def abort(self, value: tuple[HubPin, tuple[int, bool]]) -> DirectoryReceipt: ...
    def update(self, value: tuple[HubPin, str, str, str]) -> DirectoryReceipt: ...
    def diagnostic(self, value: tuple[HubPin, str]) -> DirectoryReceipt: ...
    def recovery(self, value: HubPin) -> DirectoryReceipt: ...
    def erase(self, value: HubPin) -> DirectoryReceipt: ...


class _DirectoryModule(Protocol):
    def ChannelHubDirectory(self, version: int) -> _DirectoryPort: ...


def _decode_row(row: HubRow) -> NativeHubRow:
    pin, provider, kind, binding, value, ticket, epoch, diagnostic = row
    snapshot, observed = _decode((0, value, ticket))
    if not pin[0] or pin[1] <= 0 or epoch < 0:
        raise EndpointHubInvariantError("native endpoint hub directory returned an invalid identity")
    return NativeHubRow(pin, provider, kind, binding, snapshot, observed, epoch, diagnostic)


class NativeHubDirectory:
    def __init__(self, module: object) -> None:
        native = cast(_DirectoryModule, module)
        factory = bind_native_factory(lambda: ((), native.ChannelHubDirectory), (),
                                      "native endpoint hub directory contract unavailable")
        self._owner = factory(1)

    @classmethod
    def _unpack(cls, receipt: DirectoryReceipt) -> tuple[NativeHubRow | None, bool]:
        code, row, created = receipt
        _check_code(code)
        return (_decode_row(row) if row is not None else None), created

    @classmethod
    def _required(cls, receipt: DirectoryReceipt, *, pin: HubPin | None = None) -> NativeHubRow:
        row, created = cls._unpack(receipt)
        if created or row is None or (pin is not None and row.pin != pin):
            raise EndpointHubInvariantError("native endpoint hub directory receipt does not match its physical generation")
        return row

    def ensure(self, endpoint: str, provider: str, kind: str, binding: str) -> tuple[NativeHubRow, bool]:
        row, created = self._unpack(self._owner.ensure((endpoint, provider, kind, binding)))
        if row is None or row.pin[0] != endpoint:
            raise EndpointHubInvariantError("native endpoint hub discovery omitted its identity")
        return row, created

    def lookup(self, endpoint: str) -> NativeHubRow | None:
        row, created = self._unpack(self._owner.lookup(endpoint))
        if created or (row is not None and row.pin[0] != endpoint):
            raise EndpointHubInvariantError("native endpoint hub lookup returned a different identity")
        return row

    def list(self, *, published_only: bool = False) -> tuple[tuple[NativeHubRow, ...], HubPin | None]:
        code, rows, recovery = self._owner.list(published_only)
        _check_code(code)
        return tuple(_decode_row(row) for row in rows), recovery

    def bind(self, row: NativeHubRow) -> NativeDirectoryLifecycle:
        if row.ticket:
            raise EndpointHubInvariantError("native physical hub binding requires a committed discovery")
        return NativeDirectoryLifecycle(self, row)

    def recovery(self, pin: HubPin) -> NativeHubRow:
        return self._required(self._owner.recovery(pin), pin=pin)

    def erase(self, pin: HubPin) -> None:
        row, created = self._unpack(self._owner.erase(pin))
        if row is not None or created:
            raise EndpointHubInvariantError("native endpoint retirement returned unexpected ownership")


class NativeDirectoryLifecycle(NativeEndpointHubLifecycle):
    """One exact physical generation, with the existing lifecycle facade."""

    def __init__(self, directory: NativeHubDirectory, row: NativeHubRow) -> None:
        self.directory = directory
        self._ticket = row.ticket
        self._prior: EndpointHubSnapshot | None = None
        self._directory_port = _PinnedDirectoryPort(directory, row)
        self._owner = self._directory_port

    @property
    def pin(self) -> HubPin:
        return self._directory_port.pin

    @property
    def row(self) -> NativeHubRow:
        return self._directory_port.row

    def observe(self, row: NativeHubRow) -> None:
        if row.ticket != self._ticket:
            raise EndpointHubInvariantError("native endpoint hub publication receipt changed")
        self._directory_port.observe(row)

    def update_identity(self, provider: str, kind: str, binding: str) -> None:
        self.observe(self.directory._required(self.directory._owner.update((self.pin, provider, kind, binding)), pin=self.pin))

    def set_diagnostic(self, text: str) -> None:
        self.observe(self.directory._required(self.directory._owner.diagnostic((self.pin, text)), pin=self.pin))


class _PinnedDirectoryPort:
    def __init__(self, directory: NativeHubDirectory, row: NativeHubRow) -> None:
        self.directory = directory
        self.port = directory._owner
        self.pin = row.pin
        self.row = row

    def observe(self, row: NativeHubRow) -> None:
        if row.pin != self.pin:
            raise EndpointHubInvariantError("native endpoint hub generation changed")
        self.row = row

    def _observe(self, receipt: DirectoryReceipt) -> HubReceipt:
        row = self.directory._required(receipt, pin=self.pin)
        self.observe(row)
        return 0, encode_snapshot(row.snapshot), row.ticket

    def read(self) -> HubReceipt:
        return self._observe(self.port.read(self.pin))

    def prepare(self, value: tuple[int, bool]) -> HubReceipt:
        return self._observe(self.port.prepare((self.pin, value)))

    def commit(self, value: tuple[int, bool]) -> HubReceipt:
        return self._observe(self.port.commit((self.pin, value)))

    def abort(self, value: tuple[int, bool]) -> HubReceipt:
        return self._observe(self.port.abort((self.pin, value)))
