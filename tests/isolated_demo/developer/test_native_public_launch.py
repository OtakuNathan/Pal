"""The real independent partial bundle must refuse public production admission."""
from __future__ import annotations

import os
from pathlib import Path
import subprocess
import sys

import pytest


@pytest.mark.parametrize("explicit", [True, False])
def test_public_launcher_handoff_refuses_incomplete_native_graph(tmp_path, explicit):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    source = Path(__file__).resolve().parents[3] / "src"
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin" / "pal-native"
    assert binary.is_file()
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    check = """
import sys
from pathlib import Path
source, binary, root, explicit = sys.argv[1:]
sys.path.insert(0, source)
from pal.main import main
from pal import native_launch
native_launch.sysconfig.get_path = lambda name: str(Path(binary).parent) if name == "scripts" else None
actual = native_launch.os.execv
def replace(path, argv):
    assert set(k for k in sys.modules if k.startswith("pal.")) == {
        "pal.main", "pal.native_launch", "pal.cli_paths",
    }, sorted(k for k in sys.modules if k.startswith("pal."))
    assert "_pal_native_resident" not in sys.modules
    assert argv == [binary, "run", "--runtime-root", root,
                    "--installed-language-python", str(Path(sys.executable).absolute()),
                    "--installed-language-path", str(Path(source).resolve())], argv
    actual(path, argv)
native_launch.os.execv = replace
sys.argv = ["pal", "run", "--runtime-root", root] + (["--native-core"] if explicit == "1" else [])
raise SystemExit(main())
"""
    env = dict(os.environ)
    for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(key, None)
    result = subprocess.run([sys.executable, "-I", "-c", check, str(source), str(binary), str(root), str(int(explicit))],
                            env=env, capture_output=True, text=True, timeout=10)
    assert result.returncode == 2, (result.stdout, result.stderr)
    assert "complete resident graph is not linked" in result.stderr
    assert not result.stdout and not list(root.iterdir())


def public_configuration(binary, *argv):
    source = Path(__file__).resolve().parents[3] / "src"
    check = """
import sys
from pathlib import Path
source, binary, *argv = sys.argv[1:]
sys.path.insert(0, source)
from pal.main import main
from pal import native_launch
native_launch.sysconfig.get_path = lambda name: str(Path(binary).parent) if name == "scripts" else None
actual = native_launch.os.execv
def replace(path, argv):
    assert set(k for k in sys.modules if k.startswith("pal.")) == {
        "pal.main", "pal.native_launch", "pal.cli_paths", "pal.cli_arguments",
    }, sorted(k for k in sys.modules if k.startswith("pal."))
    assert "_pal_native_resident" not in sys.modules
    actual(path, argv)
native_launch.os.execv = replace
sys.argv = ["pal", *argv]
raise SystemExit(main())
"""
    env = dict(os.environ)
    for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(key, None)
    return subprocess.run([sys.executable, "-I", "-c", check, str(source), str(binary), *map(str, argv)],
                          env=env, capture_output=True, text=True, timeout=15)


def test_public_configuration_handoff_without_python_owner(tmp_path):
    import json
    from tests.isolated_demo.developer.test_native_endpoint_inspect import seed as seed_endpoints
    from tests.isolated_demo.developer.test_native_identity_inspect import _create, _seed
    from tests.isolated_demo.developer.test_native_l3_inventory import seed as seed_memory

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin/pal-native"
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    seed_endpoints(root)
    _create(root / "pal.sqlite3")
    _seed(root / "pal.sqlite3")
    seed_memory(root)
    patch = tmp_path / "patch.json"
    patch.write_text('{"model_name":"fixture"}')
    before = (root / "pal.sqlite3").read_bytes()

    routes = [
        ("identity", "show", "--timeout-seconds=2"),
        ("identity", "refresh"),
        ("control", "status"),
        ("memory", "providers"),
        ("memory", "inspect", "sqlite_vec_l3"),
        ("memory", "swap", "sqlite_vec_l3"),
        ("memory", "swap-status", "fixture-job"),
        ("memory", "swap-cancel", "fixture-job"),
        ("memory", "swap-resume", "fixture-job"),
        ("memory", "embedding", "plan", f"--patch-file={patch}"),
        ("memory", "embedding", "status"),
        ("core", "cache-reminder", "show"),
        ("llm", "list", "--all"),
    ]
    for route in routes:
        args = (*route, "--runtime-root", str(root), "--json")
        direct_args = [str(binary), *args]
        # Native parser itself uses separate option values; the public
        # argument adapter accepts the established argparse spellings.
        direct_args = [part for value in direct_args for part in (
            value.split("=", 1) if value.startswith("--") and "=" in value else [value])]
        direct = subprocess.run(direct_args, capture_output=True, text=True, timeout=15)
        actual = public_configuration(binary, *args)
        expected_code = 2 if route in {("identity", "refresh"), ("control", "status"), ("memory", "swap", "sqlite_vec_l3"), ("memory", "swap-status", "fixture-job"), ("memory", "swap-cancel", "fixture-job"), ("memory", "swap-resume", "fixture-job")} else 0
        assert actual.returncode == direct.returncode == expected_code, (route, actual, direct)
        assert json.loads(actual.stdout) == json.loads(direct.stdout), route
        assert (root / "pal.sqlite3").read_bytes() == before

    # An explicit empty patch is a typed refusal, never a read success.
    result = public_configuration(binary, "core", "cache-reminder", "configure", "--runtime-root", root, "--json")
    assert result.returncode == 2 and json.loads(result.stdout)["stage"] == "input", result
    assert (root / "pal.sqlite3").read_bytes() == before

    # Explicit human settings patch uses the same native owner and
    # only the accepted settings change, never a Python implementation.
    result = public_configuration(binary, "core", "cache-reminder", "configure", "--runtime-root", str(root),
                                  "--json", "--mode=keep-alive", "--no-enabled", "--lead-seconds=+٠_٤٥")
    assert result.returncode == 0, result
    assert json.loads(result.stdout)["state"]["lead_seconds"] == 45
    state = public_configuration(binary, "core", "cache-reminder", "show", "--runtime-root", root, "--json")
    assert json.loads(state.stdout)["state"] == json.loads(result.stdout)["state"]
    assert not (root / "config.toml").exists() and not (root / "memory/embedding-migration.json").exists()


def test_public_configuration_selected_missing_executable_does_not_fall_back(tmp_path):
    import json
    binary = tmp_path / "pal-native"
    binary.symlink_to(tmp_path / "absent")
    root = tmp_path / "root"
    root.mkdir()
    (root / "pal.sqlite3").touch()
    result = public_configuration(binary, "memory", "embedding", "status", "--runtime-root", root, "--json")
    assert result.returncode == 2 and json.loads(result.stdout)["outcome"] == "not_applied", result
    assert not (root / "packages").exists() and not (root / "memory").exists()


def test_public_endpoint_delete_uses_the_native_offline_owner(tmp_path):
    import shutil
    from tests.isolated_demo.developer.test_native_endpoint_mutation import (
        diagnostic, dump_state, legacy_delete, setup,
    )
    from pal.packages.process import runtime_lease

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin/pal-native"
    root = tmp_path / "root"
    legacy = tmp_path / "legacy"
    setup(root)
    shutil.copytree(root, legacy)
    before = dump_state(root)

    # A real held owner lease is a refusal, not permission to retry via
    # the historical Python repository or change a live configuration.
    with runtime_lease(root):
        refusal = public_configuration(binary, "llm", "delete", "fixture-z", "--runtime-root", root)
    assert refusal.returncode == 2 and not refusal.stdout
    assert diagnostic(refusal)["stage"] == "root_lock"
    assert dump_state(root) == before

    actual = public_configuration(binary, "llm", "delete", "--runtime-root", root, " fixture-z ")
    oracle = legacy_delete(legacy, " fixture-z ")
    assert actual.returncode == oracle.returncode == 0, (actual, oracle)
    assert actual.stdout == oracle.stdout
    assert dump_state(root) == dump_state(legacy)
    assert all(row[0] != "fixture-z" for row in dump_state(root)[0])
    assert not any(key in {"active_llm_endpoint_id", "think_level:fixture-z"}
                   for key, _, _ in dump_state(root)[1])

    refusal = public_configuration(binary, "llm", "delete", "fixture-z", "--runtime-root", root)
    assert refusal.returncode == 2 and not refusal.stdout
    assert diagnostic(refusal)["stage"] == "missing"
    assert dump_state(root) == dump_state(legacy)

    # A selected broken install does not re-enter the portable repository.
    broken = tmp_path / "broken"
    broken.mkdir()
    missing = broken / "pal-native"
    missing.symlink_to(broken / "absent")
    refusal = public_configuration(missing, "llm", "delete", "fixture-disabled", "--runtime-root", root)
    assert refusal.returncode == 2 and not refusal.stdout
    assert "configuration executable is unavailable" in refusal.stderr
    assert dump_state(root) == dump_state(legacy)


def test_public_native_endpoint_declaration_and_presentation(tmp_path):
    import json
    from pal.packages.process import runtime_lease
    from tests.isolated_demo.developer.test_native_endpoint_mutation import diagnostic, dump_state, setup
    from tests.isolated_demo.developer.test_native_endpoint_insert import declaration, row
    from tests.isolated_demo.developer.test_native_endpoint_presentation import endpoint_rows

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    binary = prefix / "bin/pal-native"
    root = tmp_path / "runtime"
    setup(root)
    before = dump_state(root)
    candidate = tmp_path / "endpoint declaration.json"
    declared = declaration()
    candidate.write_text(json.dumps(declared, ensure_ascii=False))

    args = ("llm", "add", f"--declaration={candidate}", "--runtime-root", root)
    with runtime_lease(root):
        refusal = public_configuration(binary, *args)
    assert refusal.returncode == 2 and diagnostic(refusal)["stage"] == "root_lock"
    assert dump_state(root) == before
    actual = public_configuration(binary, *args)
    assert actual.returncode == 0, actual
    assert row(root) == declared
    assert dump_state(root)[1:] == before[1:]
    assert endpoint_rows(root).keys() == {"fixture-new", *[item[0] for item in before[0]]}
    inserted = dump_state(root)
    duplicate = public_configuration(binary, *args)
    assert duplicate.returncode == 2 and diagnostic(duplicate)["stage"] == "exists"
    assert dump_state(root) == inserted

    updated = public_configuration(binary, "llm", "update", "--runtime-root", root, "fixture-new",
                                   "--display-name=新名字", "--clear-notes", "--priority=-5")
    assert updated.returncode == 0, updated
    actual_row = endpoint_rows(root)["fixture-new"]
    assert actual_row["display_name"] == "新名字" and actual_row["notes"] is None and actual_row["priority"] == -5
    assert actual_row["model_id"] == declared["model_id"] and actual_row["base_url"] == declared["base_url"]
    assert dump_state(root)[1:] == before[1:]
    after = dump_state(root)

    for invalid in (
        ("--priority", "1", "--priority", "2"),
        ("--clear-notes", "--clear-notes"),
        ("--notes", "value", "--clear-notes"),
        ("--wire-shape", "openai_response"),
        ("--runtime-root", root, "--priority", "1"),
    ):
        refusal = public_configuration(binary, "llm", "update", "fixture-new", "--runtime-root", root, *invalid)
        assert refusal.returncode == 2 and dump_state(root) == after, refusal
    refusal = public_configuration(binary, "llm", "add", "--runtime-root", root,
                                   "--declaration", candidate, "--declaration", candidate)
    assert refusal.returncode == 2 and dump_state(root) == after
    missing = tmp_path / "uninstalled" / "pal-native"
    for args in (
        ("llm", "add", "--declaration", candidate, "--runtime-root", root),
        ("llm", "update", "fixture-new", "--notes", "not applied", "--runtime-root", root),
    ):
        refusal = public_configuration(missing, *args)
        assert refusal.returncode == 2 and "configuration executable is unavailable" in refusal.stderr
        assert dump_state(root) == after
