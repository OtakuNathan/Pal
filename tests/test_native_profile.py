"""Native owner selection is explicit and frozen before runtime composition."""
from types import SimpleNamespace

import pytest

from tests.legacy_host.native_profile import _EXECUTION, _PILOTS, select_native_profile


def module(**overrides):
    values = {feature: 1 for _, feature in _EXECUTION}
    values.update({key: 1 for key in (
        "EXECUTION_SNAPSHOT_CAPTURE_ENABLED", "EXECUTION_SNAPSHOT_REAP_ENABLED",
        "EXECUTION_SNAPSHOT_SWEEP_ENABLED", "EXECUTION_SNAPSHOT_PREVIEW_ENABLED",
        "FROZEN_TOOL_SURFACE_ENABLED", "HTTP_ENABLED", "WS_ENABLED", "MODEL_SERVICE_ENABLED", "HISTORY_CUT_ENABLED", "HISTORY_RUN_ENABLED", "HISTORY_CUT_CHECKPOINT_ENABLED",
        "HISTORY_PAYLOAD_ENABLED", "HISTORY_ROUND_ENABLED", "HISTORY_CHECKPOINT_DELTA_ENABLED", "HISTORY_CHECKPOINT_PIN_ENABLED", "HISTORY_RESTORE_ROOT_ENABLED", "HISTORY_COLD_RECORD_ENABLED",
        "PERSISTENCE_V2_ENABLED", "PERSISTENCE_NATIVE_MASTER_KEY_ENABLED", "PERSISTENCE_ASYNC_ENABLED", "PERSISTENCE_SNAPSHOT_AUTHORITY_ENABLED", "PERSISTENCE_RECOVERY_VIEW_ENABLED", "PERSISTENCE_TYPED_SHELL_ENABLED",
    )})
    values["HISTORY_COLD_RECORD_ENABLED"] = 7
    return SimpleNamespace(**(values | overrides))


def test_default_native_profile_and_legacy_fence(tmp_path):
    root = tmp_path / "runtime"
    profile = select_native_profile(module(), root, {})
    assert profile.mode == "default"
    profile.require_default_subsystems()
    assert profile.snapshot and profile.logical and profile.gate and profile.execution
    assert profile.http and profile.websocket and profile.history_cut and profile.history_payload
    assert profile.persistence and profile.persistence_reason == "new_runtime"
    assert profile.model and profile.direct and profile.model_auto  # per-request policy negotiation
    assert not root.exists()  # composition itself opens no writable state
    data = root / "data" / "core"
    data.mkdir(parents=True)
    legacy = data / "resident_checkpoint.json"
    legacy.write_bytes(b"preserve")
    profile = select_native_profile(module(), root, {})
    assert not profile.persistence and profile.persistence_reason == "legacy_requires_explicit_migration"
    assert legacy.read_bytes() == b"preserve"
    (data / "resident_state.v2.head").touch()
    profile = select_native_profile(module(), root, {})
    assert profile.persistence and profile.persistence_reason == "existing_mapped"


def test_explicit_pilots_preserve_matrix_and_dependency_closure(tmp_path):
    root = tmp_path / "runtime"
    profile = select_native_profile(module(), root, {_PILOTS["snapshot"]: "1", _PILOTS["http"]: "0"})
    assert profile.mode == "pilot"
    assert all(getattr(profile, name) for name, _ in _EXECUTION)
    assert not profile.http and not profile.websocket and not profile.history_payload and not profile.persistence
    direct = select_native_profile(module(), root, {_PILOTS["direct"]: "1"})
    assert direct.direct and direct.projection and direct.model and not direct.model_auto
    assert not direct.execution and not direct.persistence
    explicit_zero = select_native_profile(module(), root, {_PILOTS["execution"]: "0"})
    assert explicit_zero.mode == "pilot" and not explicit_zero.execution and not explicit_zero.http
    assert select_native_profile(None, root, {_PILOTS["direct"]: "1"}).mode == "python"


def test_partial_wheel_is_observable_but_not_admitted_as_default(tmp_path):
    profile = select_native_profile(module(EXECUTION_WORKER_ENABLED=0, HTTP_ENABLED=0,
                                           HISTORY_PAYLOAD_ENABLED=0, PERSISTENCE_ASYNC_ENABLED=0), tmp_path, {})
    assert profile.execution and profile.gate and profile.registry
    assert not profile.worker and not profile.result and not profile.snapshot
    assert not profile.http and profile.history_cut and not profile.history_payload
    assert not profile.persistence and profile.persistence_reason == "native_journal_unavailable"
    with pytest.raises(RuntimeError, match="missing mandatory subsystem: execution_worker"):
        profile.require_default_subsystems()
    explicit = select_native_profile(module(), tmp_path, {_PILOTS["execution"]: "0"})
    assert explicit.mode == "pilot"
    explicit.require_default_subsystems()


def test_old_journal_cannot_bind_new_snapshot_authority(tmp_path):
    import pytest
    from pal.memory.persistence.native_journal import NativeMappedJournalStore

    old = module(PERSISTENCE_SNAPSHOT_AUTHORITY_ENABLED=0)
    profile = select_native_profile(old, tmp_path, {})
    assert not profile.persistence and profile.persistence_reason == "native_journal_unavailable"
    with pytest.raises(RuntimeError, match="snapshot authority"):
        NativeMappedJournalStore(tmp_path, old)


def test_old_journal_cannot_bind_native_recovery_view(tmp_path):
    import pytest
    from pal.memory.persistence.native_journal import NativeMappedJournalStore

    old = module(PERSISTENCE_RECOVERY_VIEW_ENABLED=0)
    profile = select_native_profile(old, tmp_path, {})
    assert not profile.persistence and profile.persistence_reason == "native_journal_unavailable"
    with pytest.raises(RuntimeError, match="resident recovery view"):
        NativeMappedJournalStore(tmp_path, old)


def test_old_journal_cannot_bind_native_typed_shell(tmp_path):
    import pytest
    from pal.memory.persistence.native_journal import NativeMappedJournalStore

    old = module(PERSISTENCE_TYPED_SHELL_ENABLED=0, HISTORY_CHECKPOINT_DELTA_ENABLED=1)
    profile = select_native_profile(old, tmp_path, {})
    assert not profile.persistence and profile.persistence_reason == "native_journal_unavailable"
    with pytest.raises(RuntimeError, match="typed snapshot shell"):
        NativeMappedJournalStore(tmp_path, old, history_delta=True)


def test_old_cold_record_image_does_not_admit_joined_snapshot_contract(tmp_path):
    for version in (1, 2, 3, 4, 5, 6):
        profile = select_native_profile(module(HISTORY_COLD_RECORD_ENABLED=version), tmp_path, {})
        assert profile.history_cut and not profile.history_payload
