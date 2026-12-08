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


def test_public_embedding_inspection_handoff_without_python_owner(tmp_path):
    import json
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (Path(build) / "pal-native").is_file():
        pytest.skip("private standalone native bundle not built")
    source = Path(__file__).resolve().parents[3] / "src"
    prefix = tmp_path / "installed"
    installed = subprocess.run(["cmake", "--install", str(Path(build).resolve()),
                                "--prefix", str(prefix), "--component", "NativeBootstrap"],
                               capture_output=True, text=True, timeout=30)
    assert installed.returncode == 0, (installed.stdout, installed.stderr)
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    (root / "pal.sqlite3").touch()
    patch = tmp_path / "patch.json"
    patch.write_text('{"model_name":"fixture"}')
    check = """
import sys
from pathlib import Path
source, binary, root, patch, action = sys.argv[1:]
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
    actual(path, argv)
native_launch.os.execv = replace
sys.argv = ["pal", "memory", "embedding", action, "--runtime-root", root, "--json"]
if action == "plan":
    sys.argv += ["--patch-file", patch]
raise SystemExit(main())
"""
    env = dict(os.environ)
    for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(key, None)
    for action in ("plan", "status"):
        result = subprocess.run([sys.executable, "-I", "-c", check, str(source),
                                 str(prefix / "bin/pal-native"), str(root), str(patch), action],
                                env=env, capture_output=True, text=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        result = json.loads(result.stdout)
        assert result["status"] == "ok"
        if action == "plan":
            assert result["state"]["target_identity"]["model_name"] == "fixture"
            assert result["state"]["reembedding_required"]
        else:
            assert result["state"] == {}
    assert not (root / "memory").exists() and not (root / "config.toml").exists()
