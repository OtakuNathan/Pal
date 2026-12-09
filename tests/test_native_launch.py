"""Public native launch cannot select an old Python business owner."""
from __future__ import annotations

import sys
from pathlib import Path
from unittest.mock import AsyncMock, patch

import pytest

from pal import native_launch
from pal.main import main


def test_native_intent_and_explicit_rollback(tmp_path, monkeypatch):
    path = tmp_path / "pal-native"
    monkeypatch.setattr(native_launch, "find_spec", lambda _: None)
    assert not native_launch.requested_native(None, path)
    assert native_launch.requested_native(True, path)
    assert not native_launch.requested_native(False, path)
    path.symlink_to(tmp_path / "missing")
    assert native_launch.requested_native(None, path)  # broken installation is not a fallback
    path.unlink()
    monkeypatch.setattr(native_launch, "find_spec", lambda _: object())
    assert native_launch.requested_native(None, path)
    assert not native_launch.requested_native(False, path)


@pytest.mark.parametrize("explicit", [True, False])
def test_native_run_error_never_enters_mixed_or_legacy_owner(tmp_path, monkeypatch, capsys, explicit):
    binary = tmp_path / "bin" / "pal-native"
    monkeypatch.setattr(native_launch, "installed_executable", lambda: binary)
    monkeypatch.setattr(native_launch, "find_spec", lambda _: object())
    monkeypatch.setattr(sys, "argv", ["pal", "run", "--runtime-root", str(tmp_path), *(["--native-core"] if explicit else [])])
    with (
        patch("pal.main._build_parser", side_effect=AssertionError("eager CLI assembly")),
        patch("pal.main._run_resident", new_callable=AsyncMock) as legacy,
        patch("pal.native_launch.os.execv", side_effect=FileNotFoundError("missing bundle")) as replace,
    ):
        assert main() == 2
    replace.assert_called_once_with(binary, [str(binary), "run", "--runtime-root", str(tmp_path)])
    legacy.assert_not_called()
    assert "native resident executable is unavailable" in capsys.readouterr().err
    assert not (tmp_path / "pal.sqlite3").exists()


def test_explicit_legacy_run_ignores_native_installation(tmp_path, monkeypatch):
    monkeypatch.setattr(sys, "argv", ["pal", "run", "--runtime-root", str(tmp_path), "--python-core"])
    monkeypatch.setattr(native_launch, "find_spec", lambda _: pytest.fail("native extension lookup during rollback"))
    with (
        patch("pal.native_launch.os.execv") as replace,
        patch("pal.main._run_resident", new_callable=AsyncMock, return_value=17) as legacy,
    ):
        assert main() == 17
    replace.assert_not_called()
    assert legacy.await_args.args[0].runtime_root == tmp_path


def test_installed_native_path_not_selected_from_search_path(monkeypatch, tmp_path):
    scripts = tmp_path / "actual installation" / "bin"
    monkeypatch.setattr(native_launch.sysconfig, "get_path", lambda name: str(scripts) if name == "scripts" else pytest.fail(name))
    monkeypatch.setenv("PATH", str(tmp_path / "other"))
    assert native_launch.installed_executable() == scripts / "pal-native"


def test_native_declaration_route_does_not_intercept_legacy_add(monkeypatch):
    monkeypatch.setattr(native_launch, "installed_executable", lambda: pytest.fail("legacy add selected native declaration"))
    assert native_launch.launch_configuration(["llm", "add", "--provider", "fixture", "--model-id", "model"]) is None
