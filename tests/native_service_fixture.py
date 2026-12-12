"""Installed service fixture with a private socket and offline model peer."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import signal
import sqlite3
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_active_tools import _read_ready_event
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed


@contextmanager
def installed_services(root, url, *plugins, restart=False, management=False,
                       memory=False, public_cli=False, package_fixture=None, channel_fixture=None,
                       passive_plugins=(), ready_event=None, closed_event=None):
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
    package_site = site
    if package_fixture:
        package_site = root / "fixture-site"
        if not restart:
            shutil.copytree(site / "pal", package_site / "pal")
            package_fixture(package_site / "pal/plugins_builtin")
    if not restart:
        with sqlite3.connect(_seed(root, url)) as conn:
            if "web_search" in plugins:
                conn.execute("""CREATE TABLE web_search_providers(provider_id TEXT PRIMARY KEY,provider_kind TEXT,
                    display_name TEXT,enabled INTEGER,priority INTEGER,settings_blob TEXT,auth_material_blob TEXT,
                    notes TEXT,created_at TEXT,updated_at TEXT)""")
            conn.execute("UPDATE llm_endpoints SET context_window=65536")
            conn.execute("DELETE FROM channel_endpoints")
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                         ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                          "{}", "{}", "created", "original", None))
            if channel_fixture:
                channel_fixture(root, conn)
        if memory:
            from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
            from tests.isolated_demo.developer.test_native_memory_review_control import _legacy

            _legacy(root, SEED, {})
        (root / "config").mkdir(exist_ok=True)
        modules = [f"pal.plugins_builtin.{name}.native_tools" for name in plugins]
        if memory:
            modules.append("pal.plugins_builtin.memory.native_tools")
        if management:
            modules.append("pal.plugins.native_tools")
        if modules:
            (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": modules}))
        for name in plugins + passive_plugins + (("sqlite_vec_l3",) if memory else ()):
            manifest = root / f"plugins/_builtin/{name}/plugin.toml"
            manifest.parent.mkdir(parents=True)
            manifest.write_bytes((package_site / f"pal/plugins_builtin/{name}/plugin.toml").read_bytes())
    cmd = [prefix / "bin/pal-native", "run", "--runtime-root", root,
           "--installed-language-python", python, "--installed-language-path", site]
    if public_cli:
        assert not package_fixture
        cmd = [prefix / "bin/pal", "run", "--runtime-root", root]
    if package_fixture:
        cmd[-1:] = [package_site, "--installed-language-path", site]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env, cwd=root)
    started = False
    try:
        event = _read_ready_event(proc)
        started = True
        if ready_event is not None:
            ready_event.update(event)
        yield proc
    finally:
        # A startup error is emitted before rollback completes and can
        # precede installation of the host's signal handlers.
        if started and proc.poll() is None:
            proc.send_signal(signal.SIGINT)
        out, err = proc.communicate(timeout=25)
    assert proc.returncode == 0, (out, err)
    if closed_event is not None:
        events = [json.loads(line) for line in out.splitlines() if line.strip()]
        terminal, = [event for event in events if event["event"] == "closed"]
        closed_event.update(terminal)
