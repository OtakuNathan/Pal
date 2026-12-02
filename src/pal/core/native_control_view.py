"""Published resident control observations and their public display vocabulary."""
from enum import IntEnum
from typing import Any, Mapping, NamedTuple


class ControlProbe(IntEnum):
    MEMORY_MAINTENANCE = 0
    QUEUED_INPUTS = 1
    COMPACTION_ACTIVE = 2
    BACKGROUND_ELIGIBLE = 3
    EFFECTS_DRAINED = 4


class Activity(IntEnum):
    IDLE = 0
    QUEUED = 1
    SIDE_TURN = 2
    RUNNING = 3
    FINALIZING = 4
    MAINTENANCE = 5
    QUIESCING = 6


class Busy(IntEnum):
    NONE = 0
    MAIN_TURN = 1
    SIDE_TURN = 2
    QUEUED = 3
    MAINTENANCE = 4


_ACTIVITY_LABELS = {
    Activity.IDLE: "idle",
    Activity.QUEUED: "queued (waiting to start a turn)",
    Activity.SIDE_TURN: "in_turn (processing a side question)",
    Activity.RUNNING: "in_turn (processing a turn)",
    Activity.FINALIZING: "finalizing (finishing a turn)",
    Activity.MAINTENANCE: "memory_maintenance (sleeping)",
    Activity.QUIESCING: "quiescing (preparing to stop)",
}
_BUSY_LABELS = {
    Busy.NONE: "",
    Busy.MAIN_TURN: "a turn is active or finishing",
    Busy.SIDE_TURN: "a side question is active or finishing",
    Busy.QUEUED: "earlier messages are waiting",
    Busy.MAINTENANCE: "compaction or maintenance is in progress",
}


class ControlStatus(NamedTuple):
    active_turns: int
    queued_inputs: int
    quiescing: bool
    memory_maintenance: bool
    activity: Activity
    busy: Busy

    @property
    def activity_text(self) -> str:
        return _ACTIVITY_LABELS[self.activity]

    @property
    def busy_reason(self) -> str:
        return _BUSY_LABELS[self.busy]

    @classmethod
    def from_legacy(cls, view: Mapping[str, Any]) -> "ControlStatus":
        main = view["phase"] != "idle"
        side = view["temporary_hold"] is not None
        queued = view["pending_users"]
        barriers = view["barriers"]
        quiescing = any(name.startswith("quiescing") for name in barriers)
        maintenance = "memory_maintenance" in barriers
        if quiescing:
            activity = Activity.QUIESCING
        elif maintenance:
            activity = Activity.MAINTENANCE
        elif view["phase"] == "finalizing":
            activity = Activity.FINALIZING
        elif main:
            activity = Activity.RUNNING
        elif side:
            activity = Activity.SIDE_TURN
        elif queued:
            activity = Activity.QUEUED
        else:
            activity = Activity.IDLE
        if main:
            busy = Busy.MAIN_TURN
        elif side:
            busy = Busy.SIDE_TURN
        elif queued:
            busy = Busy.QUEUED
        elif barriers or view["other_work"]:
            busy = Busy.MAINTENANCE
        else:
            busy = Busy.NONE
        return cls(int(main) + int(side), queued, quiescing, maintenance, activity, busy)


def legacy_probe(view: Mapping[str, Any], probe: ControlProbe) -> bool:
    if probe is ControlProbe.MEMORY_MAINTENANCE:
        return "memory_maintenance" in view["barriers"]
    if probe is ControlProbe.QUEUED_INPUTS:
        return bool(view["pending_users"])
    if probe is ControlProbe.COMPACTION_ACTIVE:
        return bool(view["compaction_active"])
    if probe is ControlProbe.BACKGROUND_ELIGIBLE:
        return bool(view["background_admission"] == "eligible")
    if probe is ControlProbe.EFFECTS_DRAINED:
        return bool(view["phase"] == "idle" and not view["owner_work_active"] and view["temporary_hold"] is None)
    raise ValueError(f"unknown resident control probe {probe!r}")
