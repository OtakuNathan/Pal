"""Installed service fixture with a private socket and offline model peer."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import signal
import sqlite3
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_active_tools import _read_ready_event
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed


@contextmanager
def installed_services(root, url, *plugins, restart=False, management=False):
    location = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not location:
        pytest.skip("requires an isolated installation")
    prefix = Path(location).absolute()
    python = prefix / "bin/python"
    site = Path(subprocess.check_output(
        [python, "-I", "-c", "import pal, pathlib; print(pathlib.Path(pal.__file__).parents[1])"], text=True,
    ).strip())
    assert site.is_relative_to(prefix)
    env = {k: v for k, v in os.environ.items() if not k.startswith("PAL_NATIVE_") and k not in {"PYTHONPATH", "PYTHONHOME"}}
    env.update(PAL_SYNTHETIC_HOST_KEY="private-fixture-key", NO_PROXY="127.0.0.1,localhost")
    if not restart:
        with sqlite3.connect(_seed(root, url)) as conn:
            conn.execute("UPDATE llm_endpoints SET context_window=65536")
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                         ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                          "{}", "{}", "created", "original", None))
        (root / "config").mkdir(exist_ok=True)
        (root / "config/native_tool_providers.json").write_text(json.dumps({
            "modules": [f"pal.plugins_builtin.{name}.native_tools" for name in plugins]
                       + (["pal.plugins.native_tools"] if management else []),
        }))
        for name in plugins:
            manifest = root / f"plugins/_builtin/{name}/plugin.toml"
            manifest.parent.mkdir(parents=True)
            manifest.write_bytes((site / f"pal/plugins_builtin/{name}/plugin.toml").read_bytes())
    cmd = [prefix / "bin/pal-native", "run", "--runtime-root", root,
           "--installed-language-python", python, "--installed-language-path", site]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env, cwd=root)
    try:
        _read_ready_event(proc)
        yield proc
    finally:
        proc.send_signal(signal.SIGINT)
        out, err = proc.communicate(timeout=25)
    assert proc.returncode == 0, (out, err)
