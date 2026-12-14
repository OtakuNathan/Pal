"""Background work keeps only its owning module generation alive."""
from __future__ import annotations

from dataclasses import dataclass, field
from threading import RLock
from typing import Protocol


BUSY_MODULE_WORK = "Module has active background work; interrupt it or wait for completion before unloading"


class BackgroundLeasePort(Protocol):
    def close(self) -> None: ...


class BackgroundWorkPort(Protocol):
    @property
    def retired(self) -> bool: ...
    def acquire(self) -> BackgroundLeasePort | None: ...
    def check_idle(self) -> None: ...
    def retire(self) -> None: ...
    def resume(self) -> None: ...


@dataclass
class ModuleBackgroundLease:
    owner: ModuleBackgroundWork
    token: object

    def close(self) -> None:
        with self.owner._lock:
            self.owner._active.discard(self.token)


@dataclass
class ModuleBackgroundWork:
    _active: set[object] = field(default_factory=set, repr=False)
    _retired: bool = field(default=False, repr=False)
    _lock: RLock = field(default_factory=RLock, repr=False)

    @property
    def retired(self) -> bool:
        with self._lock:
            return self._retired

    def acquire(self) -> ModuleBackgroundLease | None:
        with self._lock:
            if self._retired:
                return None
            token = object()
            self._active.add(token)
            return ModuleBackgroundLease(self, token)

    def check_idle(self) -> None:
        with self._lock:
            if self._active:
                raise RuntimeError(BUSY_MODULE_WORK)

    def retire(self) -> None:
        with self._lock:
            self.check_idle()
            self._retired = True

    def freeze_for_adoption(self) -> bool:
        """Return the prior candidate state while fencing all new work."""
        with self._lock:
            self.check_idle()
            was_retired = self._retired
            self._retired = True
            return was_retired

    def resume(self) -> None:
        with self._lock:
            self._retired = False
