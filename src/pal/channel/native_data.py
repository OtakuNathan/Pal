"""Native channel endpoint data facade, independent of provider I/O."""
from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path
from typing import Any, Protocol, cast

from pal.foundation import utc_now
from pal.foundation.native_contracts import bind_native_factory

Status = tuple[int, int, int, int]
Row = tuple[str, str, str, bool, int | None, str | None, bool, bool, bool, bool, bool,
            str, str, str, str, str | None]
Receipt = tuple[Status, tuple[Row, ...]]
Command = (tuple[int, str] | tuple[int, str | None, bool] | tuple[int, str, str]
           | tuple[int, str, str, int, tuple[object, ...]] | tuple[int, str, str, bool]
           | tuple[int, str, str, str | None])


class _Owner(Protocol):
    def status(self) -> Status: ...
    def apply(self, command: Command) -> Receipt: ...


class _Module(Protocol):
    CHANNEL_DATA_ENABLED: int
    def ChannelData(self, path: str) -> _Owner: ...


@dataclass(frozen=True, slots=True)
class EndpointRecord:
    endpoint_id: str
    channel_kind: str
    binding_key: str
    enabled: bool
    max_message_chars: int | None
    preferred_parse_mode: str | None
    segment_by_default: bool
    preserve_code_blocks: bool
    supports_typing: bool
    supports_receipt_marker: bool
    supports_message_edit: bool
    binding_metadata: dict[str, Any]
    send_policy_blob: dict[str, Any]
    created_at: str
    updated_at: str
    detached_at: str | None

    @classmethod
    def decode(cls, row: Row) -> EndpointRecord:
        (identity, kind, binding, enabled, limit, mode, segment, preserve, typing,
         marker, edit, raw_metadata, raw_policy, created, updated, detached) = row
        metadata, policy = json.loads(raw_metadata), json.loads(raw_policy)
        if not isinstance(metadata, dict) or not isinstance(policy, dict):
            raise RuntimeError("native endpoint data receipt mismatch")
        return cls(identity, kind, binding, enabled, limit, mode, segment, preserve, typing,
                   marker, edit, metadata, policy, created, updated, detached)


_FIELDS = ("channel_kind", "binding_key", "enabled", "max_message_chars", "preferred_parse_mode",
           "segment_by_default", "preserve_code_blocks", "supports_typing", "supports_receipt_marker",
           "supports_message_edit", "binding_metadata", "send_policy_blob", "detached_at")


def _check(status: Status, *, write: bool = False) -> None:
    code, system, cleanup, extent = status
    if code or extent != int(write):
        raise RuntimeError(f"native endpoint data refused (code={code}, sqlite={system}, cleanup={cleanup}, extent={extent})")


class NativeChannelEndpointRepository:
    def __init__(self, path: Path, owner: _Owner) -> None:
        _check(owner.status())
        self.database_path = path
        self._owner: _Owner | None = owner

    def _rows(self, command: Command, *, write: bool = False) -> list[EndpointRecord]:
        owner = self._owner
        if owner is None:
            raise RuntimeError("native endpoint data owner closed")
        status, rows = owner.apply(command)
        _check(status, write=write)
        return [EndpointRecord.decode(row) for row in rows]

    def _one(self, command: Command, *, write: bool = False) -> EndpointRecord | None:
        rows = self._rows(command, write=write)
        if len(rows) > 1:
            raise RuntimeError("native endpoint record identity mismatch")
        return rows[0] if rows else None

    def upsert(self, **payload: Any) -> EndpointRecord:
        identity = str(payload.pop("endpoint_id"))
        if set(payload) - set(_FIELDS):
            raise ValueError("undeclared channel endpoint field")
        mask = 0
        values: list[object] = []
        for i, name in enumerate(_FIELDS):
            value = payload.get(name)
            if name in payload:
                mask |= 1 << i
                if name in {"binding_metadata", "send_policy_blob"}:
                    if not isinstance(value, dict):
                        raise ValueError("channel endpoint configuration must be an object")
                    value = json.dumps(value, ensure_ascii=False, allow_nan=False)
            values.append(value)
        result = self._one((3, identity, utc_now(), mask, tuple(values)), write=True)
        if result is None or result.endpoint_id != identity:
            raise RuntimeError("native endpoint upsert receipt mismatch")
        return result

    def get(self, endpoint_id: str) -> EndpointRecord | None:
        return self._one((0, endpoint_id))

    def list_all(self, *, channel_kind: str | None = None) -> list[EndpointRecord]:
        return self._rows((1, channel_kind, False))

    def list_enabled(self, *, channel_kind: str | None = None) -> list[EndpointRecord]:
        return self._rows((1, channel_kind, True))

    def find_by_binding(self, *, channel_kind: str, binding_key: str) -> EndpointRecord | None:
        return self._one((2, channel_kind, binding_key))

    def set_enabled(self, endpoint_id: str, enabled: bool) -> EndpointRecord | None:
        return self._one((4, endpoint_id, utc_now(), enabled), write=True)

    def set_attached(self, endpoint_id: str, attached: bool) -> EndpointRecord | None:
        detached = None if attached else utc_now()
        return self._one((5, endpoint_id, utc_now(), detached), write=True)

    def merge_binding_metadata(self, endpoint_id: str, patch: dict[str, object]) -> EndpointRecord | None:
        return self._one((6, endpoint_id, utc_now(), json.dumps(patch, ensure_ascii=False, allow_nan=False)), write=True)

    @property
    def closed(self) -> bool:
        return self._owner is None

    def close(self) -> None:
        self._owner = None


class NativeChannelDataFactory:
    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        self._factory = bind_native_factory(lambda: ((native.CHANNEL_DATA_ENABLED,), native.ChannelData),
                                            (1,), "native channel data contract unavailable")

    def __call__(self, database: Path) -> NativeChannelEndpointRepository:
        canonical = database.resolve()
        return NativeChannelEndpointRepository(canonical, self._factory(str(canonical)))
