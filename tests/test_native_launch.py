"""Public native launch cannot select an old Python business owner."""
from __future__ import annotations

import sys
from pathlib import Path
from unittest.mock import patch

import pytest

from pal import native_launch
from pal.main import main


@pytest.mark.parametrize("explicit", [True, False])
def test_native_run_error_never_enters_mixed_or_legacy_owner(tmp_path, monkeypatch, capsys, explicit):
    binary = tmp_path / "bin" / "pal-native"
    monkeypatch.setattr(native_launch, "installed_executable", lambda: binary)
    monkeypatch.setattr(native_launch, "find_spec", lambda _: pytest.fail("resident selected by extension presence"))
    monkeypatch.setattr(sys, "argv", ["pal", "run", "--runtime-root", str(tmp_path), *(["--native-core"] if explicit else [])])
    with (
        patch("pal.main._build_parser", side_effect=AssertionError("eager CLI assembly")),
        patch("pal.main.asyncio.run", side_effect=AssertionError("Python resident selected")),
        patch("pal.native_launch.os.execv", side_effect=FileNotFoundError("missing bundle")) as replace,
    ):
        assert main() == 2
    replace.assert_called_once_with(binary, [str(binary), "run", "--runtime-root", str(tmp_path),
                                             "--installed-language-python", str(Path(sys.executable).absolute()),
                                             "--installed-language-path", str(Path(native_launch.__file__).resolve().parents[1])])
    assert "native resident executable is unavailable" in capsys.readouterr().err
    assert not (tmp_path / "pal.sqlite3").exists()


def test_native_language_location_preserves_venv_launcher_and_ignores_ambient_paths(tmp_path, monkeypatch):
    system = tmp_path / "system-python"
    system.touch()
    venv = tmp_path / "venv" / "bin" / "python"
    venv.parent.mkdir(parents=True)
    venv.symlink_to(system)
    monkeypatch.setattr(sys, "executable", str(venv))
    monkeypatch.setenv("PATH", str(tmp_path / "unrelated"))
    monkeypatch.setenv("PYTHONPATH", str(tmp_path / "unrelated"))
    assert native_launch.installed_language_location() == (
        str(venv), str(Path(native_launch.__file__).resolve().parents[1]),
    )


def test_unavailable_language_location_does_not_execute_or_fall_back(tmp_path, monkeypatch, capsys):
    binary = tmp_path / "pal-native"
    monkeypatch.setattr(sys, "executable", "")
    monkeypatch.setattr(native_launch, "installed_executable", lambda: binary)
    monkeypatch.setattr(sys, "argv", ["pal", "run", "--runtime-root", str(tmp_path), "--native-core"])
    with (
        patch("pal.native_launch.os.execv") as replace,
        patch("pal.main.asyncio.run", side_effect=AssertionError("Python resident selected")),
    ):
        assert main() == 2
    replace.assert_not_called()
    assert "native language location is unavailable" in capsys.readouterr().err


def test_explicit_legacy_run_requires_separate_installation(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(sys, "argv", ["pal", "run", "--runtime-root", str(tmp_path), "--python-core"])
    monkeypatch.setattr(native_launch, "installed_executable", lambda: pytest.fail("native startup during rollback"))
    with patch("pal.main.asyncio.run", side_effect=AssertionError("legacy resident selected")):
        assert main() == 2
    assert "separate legacy installation" in capsys.readouterr().err
    assert not list(tmp_path.iterdir())


def test_installed_native_path_not_selected_from_search_path(monkeypatch, tmp_path):
    scripts = tmp_path / "actual installation" / "bin"
    monkeypatch.setattr(native_launch.sysconfig, "get_path", lambda name: str(scripts) if name == "scripts" else pytest.fail(name))
    monkeypatch.setenv("PATH", str(tmp_path / "other"))
    assert native_launch.installed_executable() == scripts / "pal-native"


def test_native_declaration_route_does_not_intercept_legacy_add(monkeypatch):
    monkeypatch.setattr(native_launch, "installed_executable", lambda: pytest.fail("legacy add selected native declaration"))
    assert native_launch.launch_configuration(["llm", "add", "--provider", "fixture", "--model-id", "model"]) is None


@pytest.mark.parametrize("route,tail", [
    (("identity", "show"), ()),
    (("identity", "refresh"), ()),
    (("control", "status"), ()),
    (("memory", "inspect"), ("fixture-provider",)),
    (("memory", "providers"), ()),
    (("memory", "refresh-indexes"), ("sqlite_vec_l3", "--limit", "7", "--retry-failed")),
    (("memory", "embedding", "status"), ()),
    (("memory", "embedding", "plan"), ("--patch-file", "fixture.json")),
    (("memory", "embedding", "migrate"), ("--patch-file", "fixture.json", "--batch-size", "3")),
    (("memory", "embedding", "resume"), ("--batch-size", "5")),
    (("core", "cache-reminder", "show"), ()),
    (("core", "cache-reminder", "configure"), ("--enabled",)),
    (("llm", "list"), ("--all",)),
    (("llm", "delete"), ("fixture-model",)),
])
def test_transitional_install_never_falls_back_to_shared_python_config(
    tmp_path, monkeypatch, capsys, route, tail,
):
    binary = tmp_path / "missing" / "pal-native"
    monkeypatch.setattr(native_launch, "installed_executable", lambda: binary)
    monkeypatch.setattr(native_launch, "find_spec", lambda _: object())
    monkeypatch.setattr(sys, "argv", ["pal", *route, *tail, "--runtime-root", str(tmp_path)])
    with (
        patch("pal.main._build_parser", side_effect=AssertionError("Python business owner selected")),
        patch("pal.native_launch.os.execv", side_effect=FileNotFoundError("missing bundle")) as replace,
    ):
        assert main() == 2
    assert replace.call_args.args[0] == binary
    assert replace.call_args.args[1][:1 + len(route)] == [str(binary), *route]
    assert "native configuration executable is unavailable" in capsys.readouterr().err
    assert not list(tmp_path.iterdir())


def test_portable_configuration_retains_legacy_shared_syntax(tmp_path, monkeypatch):
    monkeypatch.setattr(native_launch, "installed_executable", lambda: tmp_path / "pal-native")
    monkeypatch.setattr(native_launch, "find_spec", lambda _: None)
    assert native_launch.launch_configuration(["llm", "list", "--runtime-root", str(tmp_path)]) is None


def test_configuration_intent_lookup_failure_is_not_portable(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(native_launch, "installed_executable", lambda: tmp_path / "pal-native")
    def failed_lookup(name):
        raise ValueError("invalid installation metadata")
    monkeypatch.setattr(native_launch, "find_spec", failed_lookup)
    assert native_launch.launch_configuration(["llm", "list", "--runtime-root", str(tmp_path)]) == 2
    assert "native configuration selection failed" in capsys.readouterr().err
