"""Role-local source-reference ownership; no provider or execution authority."""
from __future__ import annotations

from abc import ABC, abstractmethod
from collections.abc import Iterable, Iterator, Mapping, MutableMapping
from typing import Callable, Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.memory.contracts import L2Entry
from pal.memory.native_proposals import encode_json_value


class RoleRecallLedger(MutableMapping[str, str], ABC):
    @abstractmethod
    def snapshot(self) -> dict[str, str]: ...

    @abstractmethod
    def with_snapshot(self, value: object) -> RoleRecallLedger: ...

    @abstractmethod
    def record(self, entries: Iterable[L2Entry]) -> None: ...

    @abstractmethod
    def remove_refs(self, identities: Iterable[str]) -> None: ...

    @abstractmethod
    def sources(self, excluded: Iterable[str] = ()) -> tuple[str, ...]: ...

    # Compatibility mapping operations are for detached DTO access; the
    # actual service uses bounded batch operations on its selected owner.
    def __getitem__(self, key: str) -> str:
        return self.snapshot()[key]

    def __iter__(self) -> Iterator[str]:
        return iter(self.snapshot())

    def __len__(self) -> int:
        return len(self.snapshot())


class PortableRoleRecallLedger(RoleRecallLedger):
    def __init__(self, rows: Mapping[str, str] | None = None) -> None:
        self._rows = dict(rows) if rows is not None else {}

    def snapshot(self) -> dict[str, str]:
        return dict(self._rows)

    def with_snapshot(self, value: object) -> PortableRoleRecallLedger:
        if not isinstance(value, dict) or any(not isinstance(key, str) or not key
                or not isinstance(ref, str) or not ref.startswith(("fact:", "case:")) for key, ref in value.items()):
            raise ValueError("invalid role recall references")
        return PortableRoleRecallLedger(value)

    def __len__(self) -> int:
        return len(self._rows)

    def __setitem__(self, key: str, value: str) -> None:
        self._rows[key] = value

    def __delitem__(self, key: str) -> None:
        del self._rows[key]

    def clear(self) -> None:
        self._rows.clear()

    def record(self, entries: Iterable[L2Entry]) -> None:
        for entry in entries:
            kind, scope, source = (str(value or "").strip() for value in (entry.kind, entry.scope, entry.source_kind))
            if scope != "behavior" and kind != "behavior_rule" and source != "behavior_advice" and entry.source_ref.startswith(("fact:", "case:")):
                self._rows[entry.entry_id] = entry.source_ref

    def remove_refs(self, identities: Iterable[str]) -> None:
        removed = set(identities)
        for key in tuple(self._rows):
            if key in removed or self._rows[key] in removed:
                del self._rows[key]

    def sources(self, excluded: Iterable[str] = ()) -> tuple[str, ...]:
        return tuple(sorted(set(self._rows.values()).difference(excluded)))


class _Owner(Protocol):
    def record(self, entries: tuple[tuple[str, str, str, str, str], ...]) -> int: ...
    def assign(self, key: str, ref: str) -> int: ...
    def erase(self, key: str) -> int: ...
    def remove(self, identities: tuple[str, ...]) -> int: ...
    def clear(self) -> int: ...
    def restore(self, raw: str) -> int: ...
    def count(self) -> tuple[int, int]: ...
    def read(self) -> tuple[int, tuple[tuple[str, str], ...]]: ...
    def sources(self, excluded: tuple[str, ...]) -> tuple[int, tuple[str, ...]]: ...


class _Module(Protocol):
    ROLE_RECALL_LEDGER_ENABLED: int
    def RoleRecallLedger(self, version: int) -> _Owner: ...


class NativeRoleRecallLedger(RoleRecallLedger):
    def __init__(self, module: object, *, _factory: Callable[[int], _Owner] | None = None) -> None:
        native = cast(_Module, module)
        self._factory = (_factory if _factory is not None else bind_native_factory(
            lambda: ((native.ROLE_RECALL_LEDGER_ENABLED,), native.RoleRecallLedger),
            (1,), "native role recall ledger contract unavailable"))
        self._owner = self._factory(1)

    @staticmethod
    def _check(code: int) -> None:
        if code == 2:
            raise ValueError("invalid role recall references")
        if code != 0:
            raise RuntimeError(f"native role recall ledger refused (code={code})")

    def snapshot(self) -> dict[str, str]:
        code, rows = self._owner.read()
        self._check(code)
        return dict(rows)

    def with_snapshot(self, value: object) -> NativeRoleRecallLedger:
        candidate = NativeRoleRecallLedger(None, _factory=self._factory)
        try:
            raw = encode_json_value(value)
        except (TypeError, ValueError) as exc:
            raise ValueError("invalid role recall references") from exc
        self._check(candidate._owner.restore(raw))
        return candidate

    def __len__(self) -> int:
        code, count = self._owner.count()
        self._check(code)
        return count

    def __setitem__(self, key: str, value: str) -> None:
        self._check(self._owner.assign(key, value))

    def __delitem__(self, key: str) -> None:
        code = self._owner.erase(key)
        if code == 3:
            raise KeyError(key)
        self._check(code)

    def clear(self) -> None:
        self._check(self._owner.clear())

    def record(self, entries: Iterable[L2Entry]) -> None:
        rows = tuple((entry.entry_id, entry.source_ref, str(entry.kind or ""),
                      str(entry.scope or ""), str(entry.source_kind or "")) for entry in entries)
        self._check(self._owner.record(rows))

    def remove_refs(self, identities: Iterable[str]) -> None:
        self._check(self._owner.remove(tuple(identities)))

    def sources(self, excluded: Iterable[str] = ()) -> tuple[str, ...]:
        code, refs = self._owner.sources(tuple(excluded))
        self._check(code)
        return refs
