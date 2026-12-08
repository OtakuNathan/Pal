"""Portal facade for the native endpoint hub lifecycle and exact publication receipt."""

from __future__ import annotations

from typing import Callable, Protocol, cast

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


def encode_snapshot(snapshot: EndpointHubSnapshot) -> HubValue:
    return (_STATES.index(snapshot.state), snapshot.physical_present, snapshot.transport_present,
            snapshot.published, snapshot.publish_when_ready)


def _decode(receipt: HubReceipt) -> tuple[EndpointHubSnapshot, int]:
    code, value, ticket = receipt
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

    def __init__(self, module: object) -> None:
        native = cast(_HubModule, module)
        self._owner = native.ChannelHubLifecycle(1)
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
    if not callable(getattr(module, "ChannelHubLifecycle", None)) or not callable(getattr(module, "reduce_channel_hub", None)):
        raise RuntimeError("native endpoint hub owner contract unavailable")
    return lambda: NativeEndpointHubLifecycle(module)
