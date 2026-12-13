"""Reference implementation of coherent settings operations for portable owners."""
from __future__ import annotations

from pal.llm.settings_contracts import (
    RuntimeSettingsAccess, SettingsChange, SettingsKeys, SettingsSnapshot, SettingsWrites,
)


class PortableSettingsSnapshots(RuntimeSettingsAccess):
    """Portable storage owner and independent oracle for the generic contract."""

    @staticmethod
    def _validate_snapshot(keys: SettingsKeys, writes: SettingsWrites) -> None:
        if (not keys or len(set(keys)) != len(keys)
                or any(not isinstance(key, str) or not key or "\0" in key for key in keys)
                or len({key for key, _ in writes}) != len(writes)
                or any(key not in keys or not isinstance(value, str) for key, value in writes)):
            raise ValueError("invalid settings snapshot")
        for key in keys:
            key.encode("utf-8", errors="strict")
        for _, value in writes:
            value.encode("utf-8", errors="strict")

    def snapshot(self, keys: SettingsKeys, /) -> SettingsSnapshot:
        self._validate_snapshot(keys, ())
        with self.selection_transaction():
            return tuple((key, self.get(key)) for key in keys)

    def patch_snapshot(self, keys: SettingsKeys, writes: SettingsWrites, /) -> SettingsChange:
        self._validate_snapshot(keys, writes)
        if not writes:
            raise ValueError("settings patch must contain at least one write")
        with self.selection_transaction():
            previous = tuple((key, self.get(key)) for key in keys)
            for key, value in writes:
                self.set(key, value)
            current = tuple((key, self.get(key)) for key in keys)
        return SettingsChange(previous, current)
