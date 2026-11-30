"""Gate occurrences and fault arming from the verified ``schedule`` stream.

``pal_native_corpus.pyi`` defines the correlation rules: a row fires at the Nth
actual reach of its Gate in its incarnation, a repeated stimulus is a distinct
row, and an armed fault fires at the named visit of the named endpoint stage
after its trigger. Nothing here invents a fault, extent or closure: the resident
records what it actually did after the injection.
"""
from __future__ import annotations

from collections.abc import Iterable, Mapping
from dataclasses import dataclass
from typing import Any

GATES: tuple[str, ...] = (
    "model_stream_open",
    "first_tool_in_flight",
    "accepted_round_saved",
    "delivery_pending",
)
FAULTS: tuple[str, ...] = (
    "schema",
    "stale",
    "unavailable",
    "revoked",
    "cancelled",
    "outbox_rejected",
    "closure_pending",
    "transport",
    "unsupported",
)
SITES: tuple[str, ...] = (
    "authority_check",
    "tool_after_issue",
    "outbox_before_accept",
    "remote_delivery",
    "memory_close",
    "close_checkpoint",
    "close_receipt",
)
REPLAY_NAMES: tuple[str, ...] = (
    "ordinary",
    "priority_and_barriers",
    "stale_teardown",
    "stop_before_accept",
    "stop_after_accept",
    "restart",
    "revoked_tool",
    "outbox_rejection",
    "remote_failure",
    "transport_loss",
    "long_history",
)


class ScheduleError(RuntimeError):
    """The fixture schedule and the actual run disagree."""


def _positive_int(value: Any, field: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
        raise ScheduleError(f"schedule {field} must be a positive integer")
    return value


@dataclass(frozen=True, slots=True)
class GateStep:
    """One validated schedule row."""

    incarnation: int
    boundary: str
    occurrence: int
    stimulus: str
    fault: str | None = None
    site: str | None = None
    visit: int | None = None

    @property
    def arms_fault(self) -> bool:
        return self.fault is not None


@dataclass(slots=True)
class _ArmedFault:
    incarnation: int
    site: str
    visit: int
    fault: str
    trigger: str
    seen: int = 0
    consumed: bool = False


class Schedule:
    """Validated schedule rows consumed by actual gate reaches."""

    def __init__(self, rows: Iterable[Mapping[str, Any]], *, script: str) -> None:
        if script not in REPLAY_NAMES:
            raise ScheduleError(f"unknown replay script: {script!r}")
        self._script = script
        self._rows: list[GateStep] = []
        self._fired: set[int] = set()
        self._reaches: dict[tuple[int, str], int] = {}
        self._armed: list[_ArmedFault] = []
        for row in rows:
            self._rows.append(self._validate(dict(row)))

    def _validate(self, row: dict[str, Any]) -> GateStep:
        incarnation = _positive_int(row.get("incarnation"), "incarnation")
        boundary = str(row.get("boundary") or "")
        if boundary not in GATES:
            raise ScheduleError(f"unknown gate boundary: {boundary!r}")
        occurrence = _positive_int(row.get("occurrence"), "occurrence")
        stimulus = str(row.get("stimulus") or "")
        if stimulus not in REPLAY_NAMES:
            raise ScheduleError(f"unknown schedule stimulus: {stimulus!r}")
        if stimulus != self._script:
            raise ScheduleError(
                f"schedule stimulus {stimulus!r} does not match selected replay {self._script!r}"
            )
        fault = row.get("fault")
        if fault is None:
            return GateStep(incarnation, boundary, occurrence, stimulus)
        fault_name = str(fault)
        if fault_name not in FAULTS:
            raise ScheduleError(f"unknown schedule fault: {fault_name!r}")
        site = str(row.get("site") or "")
        if site not in SITES:
            raise ScheduleError(f"unknown fault site: {site!r}")
        visit = _positive_int(row.get("visit"), "visit")
        return GateStep(incarnation, boundary, occurrence, stimulus, fault_name, site, visit)

    def reach(self, boundary: str, incarnation: int) -> tuple[GateStep, ...]:
        """Record one actual reach; return the rows that fire at it."""
        if boundary not in GATES:
            raise ScheduleError(f"unknown gate boundary: {boundary!r}")
        key = (incarnation, boundary)
        occurrence = self._reaches.get(key, 0) + 1
        self._reaches[key] = occurrence
        fired: list[GateStep] = []
        for index, row in enumerate(self._rows):
            if index in self._fired:
                continue
            if (row.incarnation, row.boundary, row.occurrence) != (incarnation, boundary, occurrence):
                continue
            self._fired.add(index)
            fired.append(row)
            if row.arms_fault:
                self._armed.append(
                    _ArmedFault(
                        incarnation=row.incarnation,
                        site=str(row.site),
                        visit=int(row.visit or 0),
                        fault=str(row.fault),
                        trigger=row.boundary,
                    )
                )
        return tuple(fired)

    def fault_for(self, site: str, incarnation: int) -> str | None:
        """Visit one endpoint stage; return the fault armed for this visit.

        Each armed fault counts only visits of its site at or after its trigger,
        so a stage reached earlier cannot consume it.
        """
        if site not in SITES:
            raise ScheduleError(f"unknown fault site: {site!r}")
        for armed in self._armed:
            if armed.consumed:
                continue
            if (armed.incarnation, armed.site) != (incarnation, site):
                continue
            armed.seen += 1
            if armed.seen == armed.visit:
                armed.consumed = True
                return armed.fault
        return None

    def assert_consumed(self, incarnation: int) -> None:
        """Refuse a finished run with unfired rows or untaken armed faults."""
        pending_rows = [
            row
            for index, row in enumerate(self._rows)
            if index not in self._fired and row.incarnation == incarnation
        ]
        if pending_rows:
            first = pending_rows[0]
            raise ScheduleError(
                "schedule row was never reached: "
                f"incarnation={first.incarnation} boundary={first.boundary} "
                f"occurrence={first.occurrence}"
            )
        untaken = [armed for armed in self._armed
                   if armed.incarnation == incarnation and not armed.consumed]
        if untaken:
            first = untaken[0]
            raise ScheduleError(
                "armed fault was never taken: "
                f"incarnation={first.incarnation} site={first.site} visit={first.visit} "
                f"fault={first.fault} trigger={first.trigger}"
            )
