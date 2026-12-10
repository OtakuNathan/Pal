"""Freeze the resident composition before creating its domain owners.

The default startup observes one complete native declaration set. The
differential pilot matrix is an explicit detached test input, not ambient
startup selection. A legacy on-disk journal is never silently migrated by
composition.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from collections.abc import Mapping

_EXECUTION = (
    ("execution", "EXECUTION_ROUTES_ENABLED"),
    ("gate", "EXECUTION_GATE_ENABLED"),
    ("registry", "EXECUTION_REGISTRY_ENABLED"),
    ("worker", "EXECUTION_WORKER_ENABLED"),
    ("result", "EXECUTION_RESULT_ENABLED"),
    ("output", "EXECUTION_OUTPUT_ENABLED"),
    ("catalog", "EXECUTION_CATALOG_ENABLED"),
    ("rank", "EXECUTION_RANK_ENABLED"),
    ("logical", "EXECUTION_LOGICAL_ENABLED"),
    ("snapshot", "EXECUTION_SNAPSHOT_ENABLED"),
)
_PILOTS = {
    name: f"PAL_NATIVE_EXECUTION{'' if name == 'execution' else '_' + name.upper()}_PILOT"
    for name, _ in _EXECUTION
} | {
    "surface": "PAL_NATIVE_TOOL_SURFACE_PILOT",
    "prompt_layout": "PAL_NATIVE_PROMPT_LAYOUT_PILOT",
    "http": "PAL_NATIVE_HTTP_PILOT",
    "websocket": "PAL_NATIVE_WS_PILOT",
    "history_cut": "PAL_NATIVE_HISTORY_CUT_PILOT",
    "history_payload": "PAL_NATIVE_HISTORY_PAYLOAD_PILOT",
    "model": "PAL_NATIVE_MODEL_SERVICE_PILOT",
    "projection": "PAL_NATIVE_MODEL_PROJECTION_PILOT",
    "direct": "PAL_NATIVE_MODEL_DIRECT_PILOT",
    "persistence": "PAL_NATIVE_PERSISTENCE_PILOT",
}


@dataclass(frozen=True, slots=True)
class NativeCompositionProfile:
    mode: str = "python"
    execution: bool = False
    gate: bool = False
    registry: bool = False
    worker: bool = False
    result: bool = False
    output: bool = False
    catalog: bool = False
    rank: bool = False
    logical: bool = False
    snapshot: bool = False
    surface: bool = False
    prompt_layout: bool = False
    http: bool = False
    websocket: bool = False
    history_cut: bool = False
    history_payload: bool = False
    model: bool = False
    model_auto: bool = False
    model_required: bool = False
    projection: bool = False
    direct: bool = False
    persistence: bool = False
    persistence_reason: str = "python"

    def require_default_subsystems(self) -> None:
        """Refuse a partial default graph; explicit pilot profiles are fixtures.

        Persistence, history, Prompt and Model have their own typed cold
        contracts. The remaining formerly optional planes must not select a
        Python implementation merely because a feature declaration is absent.
        """
        if self.mode != "default":
            return
        missing = tuple(name for name, available in (
            ("execution_routes", self.execution), ("execution_gate", self.gate),
            ("execution_registry", self.registry), ("execution_worker", self.worker),
            ("execution_result", self.result), ("execution_output", self.output),
            ("execution_catalog", self.catalog), ("execution_rank", self.rank),
            ("execution_logical", self.logical), ("execution_snapshot", self.snapshot),
            ("tool_surface", self.surface), ("http", self.http), ("websocket", self.websocket),
        ) if not available)
        if missing:
            raise RuntimeError("native default composition missing mandatory subsystem: " + ", ".join(missing))


def _native_flag(declarations: Mapping[str, object], name: str) -> bool:
    return declarations.get(name, 0) == 1


def require_default_environment(environment: Mapping[str, str]) -> None:
    """Ambient experimental overrides cannot choose the default graph."""
    present = tuple(variable for variable in _PILOTS.values() if variable in environment)
    if present:
        raise RuntimeError("native startup refuses ambient pilot overrides: " + ", ".join(present))


def select_native_profile(module: object | None, root: Path, environment: Mapping[str, str]) -> NativeCompositionProfile:
    """Detached comparison helper; the caller supplies an explicit matrix."""
    if module is None:
        return NativeCompositionProfile()
    if any(variable in environment for variable in _PILOTS.values()):
        pilot = {name: environment.get(variable) == "1" for name, variable in _PILOTS.items()}
        # Preserve the existing strict opt-in matrix and its dependency closure.
        for (previous, _), (current, _) in reversed(tuple(zip(_EXECUTION, _EXECUTION[1:]))):
            pilot[previous] = pilot[previous] or pilot[current]
        pilot["history_cut"] = pilot["history_cut"] or pilot["history_payload"]
        pilot["projection"] = pilot["projection"] or pilot["direct"]
        pilot["model"] = pilot["model"] or pilot["projection"]
        return NativeCompositionProfile(mode="pilot", persistence_reason="explicit_pilot", **pilot)
    return observe_native_default(module, root)


def observe_native_default(module: object, root: Path) -> NativeCompositionProfile:
    # Capture the declared ABI inventory once. Composition requires the
    # complete admitted default History, model data, Prompt and persistence
    # contracts; the startup binder also refuses a partial default set of
    # the other subsystem declarations. This function remains a detached
    # observation for diagnostics and explicit differential fixtures.
    # Do not probe runtime owners here.
    declarations = module.__dict__
    selected: dict[str, bool] = {}
    prefix = True
    for name, feature in _EXECUTION:
        prefix = prefix and _native_flag(declarations, feature)
        selected[name] = prefix
    selected["snapshot"] = selected["snapshot"] and all(_native_flag(declarations, flag) for flag in (
        "EXECUTION_SNAPSHOT_CAPTURE_ENABLED", "EXECUTION_SNAPSHOT_REAP_ENABLED",
        "EXECUTION_SNAPSHOT_SWEEP_ENABLED", "EXECUTION_SNAPSHOT_PREVIEW_ENABLED",
    ))
    selected["surface"] = _native_flag(declarations, "FROZEN_TOOL_SURFACE_ENABLED")
    selected["prompt_layout"] = _native_flag(declarations, "PROMPT_LAYOUT_ENABLED")
    selected["http"] = _native_flag(declarations, "HTTP_ENABLED")
    selected["websocket"] = _native_flag(declarations, "WS_ENABLED")
    selected["history_cut"] = (_native_flag(declarations, "HISTORY_CUT_ENABLED")
                               and _native_flag(declarations, "HISTORY_RUN_ENABLED")
                               and _native_flag(declarations, "HISTORY_CUT_CHECKPOINT_ENABLED"))
    selected["history_payload"] = selected["history_cut"] and declarations.get("HISTORY_COLD_RECORD_ENABLED") == 7 and all(_native_flag(declarations, flag) for flag in (
        "HISTORY_PAYLOAD_ENABLED", "HISTORY_ROUND_ENABLED", "HISTORY_CHECKPOINT_DELTA_ENABLED", "HISTORY_CHECKPOINT_PIN_ENABLED", "HISTORY_RESTORE_ROOT_ENABLED",
    ))
    # The model host is available independently of endpoint-policy coverage.
    # Normal composition selects a route before operation admission, while
    # explicit pilot selection remains strict and never negotiates a route.
    model = _native_flag(declarations, "MODEL_SERVICE_ENABLED")
    complete_access = model and all(_native_flag(declarations, name) for name in (
        "MODEL_API_KEY_ACCESS_ENABLED", "MODEL_SUBSCRIPTION_ACCESS_ENABLED",
        "MODEL_SECRET_STORE_ENABLED", "MODEL_VISION_PROJECTION_ENABLED",
    ))
    selected.update(model=model, projection=model, direct=model, model_auto=model, model_required=complete_access)

    from pal.memory.persistence.journal_fence import entry_exists, journal_fence, mapped_present
    with journal_fence(root, write=False) as directory:
        mapped = mapped_present(directory)
        legacy = entry_exists(directory, "resident_checkpoint.json") or entry_exists(directory, "resident_journal.jsonl")
    journal_available = all(_native_flag(declarations, feature) for feature in (
        "PERSISTENCE_V2_ENABLED", "PERSISTENCE_NATIVE_MASTER_KEY_ENABLED", "PERSISTENCE_ASYNC_ENABLED", "PERSISTENCE_SNAPSHOT_AUTHORITY_ENABLED", "PERSISTENCE_RECOVERY_VIEW_ENABLED", "PERSISTENCE_TYPED_SHELL_ENABLED",
    ))
    selected["persistence"] = journal_available and (mapped or not legacy)
    if legacy and not mapped:
        reason = "legacy_requires_explicit_migration"
    elif not journal_available:
        reason = "native_journal_unavailable"
    else:
        reason = "existing_mapped" if mapped else "new_runtime"
    return NativeCompositionProfile(mode="default", persistence_reason=reason, **selected)
