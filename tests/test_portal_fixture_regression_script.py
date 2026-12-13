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
    assert "PAL_NATIVE_LEGACY_ORACLE_ROOT" not in env


def test_inherited_build_variables_do_not_reach_the_fixtures(tmp_path, monkeypatch):
    # Built by concatenation so this test file does not select itself.
    image = "PAL_NATIVE_INCOMPATIBLE" + "_IMAGE_ROOT"
    legacy = "PAL_NATIVE_CATALOGUE_" + "LEGACY_ROOT"
    for variable in ("PAL_NATIVE_HTTP_DRIVER", "PAL_NATIVE_ARCHIVE_REDACTION_DRIVER", image, legacy):
        monkeypatch.setenv(variable, str(tmp_path / "stale"))
    live, direct = tmp_path / "live", tmp_path / "direct"
    live.mkdir()
    direct.mkdir()
    # An inherited value is not this run's evidence: only what the run
    # resolved from its own directories reaches the fixtures.
    env = regression.environment(live, direct, tmp_path / "missing-legacy", tmp_path / "missing-image")
    assert not {"PAL_NATIVE_HTTP_DRIVER", "PAL_NATIVE_ARCHIVE_REDACTION_DRIVER", image, legacy} & env.keys()
    root = tmp_path / "opposite"
    root.mkdir()
    legacy_root = tmp_path / "legacy"
    legacy_root.mkdir()
    env = regression.environment(live, direct, legacy_root, root)
    assert env[image] == str(root.resolve())
    assert env[legacy] == str(legacy_root.resolve())
    assert env["PAL_NATIVE_LEGACY_ORACLE_ROOT"] == str(legacy_root.resolve())


def test_absent_opt_in_artifacts_are_listed_instead_of_counted_as_passed(tmp_path):
    live, direct = tmp_path / "live", tmp_path / "direct"
    live.mkdir()
    direct.mkdir()
    assert [what for what, _ in regression.absent_opt_in(live, direct, tmp_path / "missing")] == [
        "native archive calendar driver beside the extension",
        "native archive redaction driver",
        "opposite-mode model image build",
    ]
    assert [what for what, _ in regression.absent_opt_in(live, direct, None)] == [
        "native archive calendar driver beside the extension",
        "native archive redaction driver",
        "opposite-mode model image build",
    ]
    (live / "native_archive_calendar_driver").write_text("", encoding="utf-8")
    (direct / "native_archive_redaction_driver").write_text("", encoding="utf-8")
    root = tmp_path / "opposite"
    root.mkdir()
    assert regression.absent_opt_in(live, direct, root) == []


def test_extension_alone_does_not_admit_model_replacement_tests(tmp_path, capsys):
    (tmp_path / ("_pal_native" + "_resident.so")).touch()
    for name in ("opaque_assembly", "paid_assembly", "strategy"):
        (tmp_path / f"pal_model_fixture_{name}.so").touch()
    assert regression.main(["--live-dir", str(tmp_path), "--output", str(tmp_path / "report")]) == 2
    assert "cache_assembly" in capsys.readouterr().err
    assert not (tmp_path / "report").exists()


def test_driver_defaults_preserve_explicit_selection_and_ignore_missing_files(tmp_path):
    env = {"PAL_NATIVE_HTTP_DRIVER": "/custom/http"}
    for name in ("native_http_port_driver", "native_ir_driver", "native_archive_redaction_driver"):
        (tmp_path / name).touch()
    regression.add_driver_defaults(env, tmp_path)
    assert env == {
        "PAL_NATIVE_HTTP_DRIVER": "/custom/http",
        "PAL_NATIVE_IR_DRIVER": str(tmp_path / "native_ir_driver"),
        "PAL_NATIVE_ARCHIVE_REDACTION_DRIVER": str(tmp_path / "native_archive_redaction_driver"),
    }


def test_batch_supplies_available_driver_to_pytest(tmp_path, monkeypatch):
    from scripts import run_test_batch as batch

    binary = tmp_path / "native_ir_driver"
    binary.touch()
    monkeypatch.setenv("PAL_NATIVE_MODEL_BUILD", str(tmp_path))
    monkeypatch.delenv("PAL_NATIVE_IR_DRIVER", raising=False)
    monkeypatch.setattr(batch.sys, "argv", ["run_test_batch.py", "core-a"])
    seen = []

    def capture(command, *, cwd, env, check):
        seen.append(env["PAL_NATIVE_IR_DRIVER"])
        return batch.subprocess.CompletedProcess(command, 7)

    monkeypatch.setattr(batch.subprocess, "run", capture)
    assert batch.main() == 7
    assert seen == [str(binary)]
    assert "PAL_NATIVE_IR_DRIVER" not in batch.os.environ
