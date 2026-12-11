"""The Portal fixture regression keeps every legacy fixture that needs the extension."""
from __future__ import annotations

import importlib.util
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("run_portal_fixture_regression", ROOT / "scripts" / "run_portal_fixture_regression.py")
assert SPEC and SPEC.loader
regression = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(regression)


def test_selects_every_fixture_that_references_the_extension():
    selected = [path.relative_to(ROOT).as_posix() for path in regression.dependent_tests()]
    assert "tests/test_native_live_bridge.py" in selected
    assert "tests/isolated_demo/developer/test_native_model_auxiliary.py" in selected
    assert "tests/test_native_strict_model.py" in selected
    # Only test modules: helper plugins and fixtures next to them are not selected.
    assert "tests/native_history_owner_plugin.py" not in selected
    assert all(name.rsplit("/", 1)[1].startswith("test_") for name in selected)
    assert len(selected) > 150


def test_summary_counts_come_from_the_last_pytest_line_only(tmp_path):
    text = "....Fss\nFAILED tests/test_x.py::test_a - assert 1 == 2\n1 failed, 4 passed, 2 skipped in 0.50s\n"
    assert regression.parse_summary(text) == {"failed": 1, "passed": 4, "skipped": 2}
    assert regression.parse_summary("Fatal Python error: Aborted\n") == {}


def test_environment_exposes_the_private_builds_only(tmp_path):
    live, direct = tmp_path / "live", tmp_path / "direct"
    live.mkdir()
    direct.mkdir()
    (direct / "native_ws_port_driver").write_text("", encoding="utf-8")
    env = regression.environment(live, direct, tmp_path / "missing-legacy")
    assert env["PYTHONPATH"].split(":")[:1] == [str(live.resolve())]
    # Built by concatenation so this test file does not select itself.
    live_variable = "PAL_NATIVE_LIVE" + "_DIR"
    assert env[live_variable] == str(live.resolve())
    assert env["PAL_NATIVE_MODEL_BUILD"] == str(direct.resolve())
    assert env["PAL_NATIVE_WS_DRIVER"] == str((direct / "native_ws_port_driver").resolve())
    assert "PAL_NATIVE_HTTP_DRIVER" not in env
    # A missing legacy checkout leaves the oracle variables unset rather than pointing elsewhere.
    assert "PAL_NATIVE_CATALOGUE_LEGACY_ROOT" not in env
    assert "PAL_NATIVE_COLD_HISTORY_LEGACY_ROOT" not in env
