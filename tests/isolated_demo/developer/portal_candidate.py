"""Build isolated v1 declarations for the standalone executable fixtures."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from pal.plugins.layout import roster
from pal.plugins.private_state import split


def runtime_python(build, root):
    if prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
        return Path(prefix).absolute() / "bin/python"
    # Keep the executable's private extension search path without installing
    # test artefacts in the interpreter running pytest.
    sdk = root.parent / "probe-sdk"
    python = sdk / "bin/python"
    if not python.exists():
        python.parent.mkdir(parents=True)
        python.symlink_to(sys.executable)
        (sdk / "lib").mkdir()
        # The installed artifact loader rejects symlinked library directories.
        images = sdk / "lib/pal-native"
        images.mkdir()
        for image in build.glob("_pal_*.so"):
            shutil.copyfile(image, images / image.name)
        cfg = Path(sys.prefix) / "pyvenv.cfg"
        if cfg.exists():
            shutil.copyfile(cfg, sdk / cfg.name)
            version = "python%d.%d" % sys.version_info[:2]
            dest = sdk / "lib" / version
            dest.mkdir()
            (dest / "site-packages").symlink_to(Path(sys.prefix) / "lib" / version / "site-packages",
                                                target_is_directory=True)
    return python


def stage_sdk(root):
    source = Path(__file__).resolve().parents[3] / "python/pal"
    site = root.parent / "fixture-sdk"
    shutil.copytree(source, site / "pal", ignore=shutil.ignore_patterns("__pycache__"))
    return site


def declare(root, *plugins, site=None, **actions):
    site = site or Path(__file__).resolve().parents[3] / "python"
    if set(plugins).intersection({"artifact", "proactive", "skill", "web_search"}):
        split(root)
    for name in plugins:
        marker = root / "plugins/_builtin" / name / "plugin.toml"
        marker.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(site / "pal/plugins_builtin" / name / marker.name, marker)
    plan = roster({name: {} for name in plugins}, **actions)
    config = root / "config/native_tool_providers.json"
    config.parent.mkdir(exist_ok=True)
    config.write_text(json.dumps(plan))


def register_fixture(root, build, site, name, body):
    folder = site / "pal/plugins_builtin" / name
    folder.mkdir()
    (folder / "plugin.toml").write_text(f'''plugin_id = "{name}"
entrypoint = "pal.plugins_builtin.{name}.runtime"
version = "1.0.0"
enabled_by_default = true
lifecycle_protocol = "raii.v1"
module_id = "{name}"
requires_ports = []
requires_plugins = []
[native_tools]
registration = "service.v1"
''')
    (folder / "__init__.py").touch()
    script = folder / "sidecar.py"
    script.write_text(body + f"""
from pal.plugins.tool_sidecar import serve_plugin
from pal.execution.native_tool_facet import FacetToolSession
from dataclasses import replace

def bind(add, state, policy):
    records = {{}}
    def declare_tool(descriptor, handler):
        records[descriptor.alias] = {{
            "domain": descriptor.domain, "use_when": descriptor.description,
            "do_not_use_when": "Outside the fixture.", "tags": list(descriptor.tags),
            "execution": {{"effect_kind": "local_read", "retry_policy": "reconcile_first"}},
        }}
        add(replace(descriptor, module_id={name!r}, namespace="operation"), handler)
    close = register_native_tools(declare_tool, state, policy)
    return FacetToolSession(close=close, search_records=records)

serve_plugin({name!r}, bind)
""")
    python = runtime_python(build, root)
    with tempfile.TemporaryDirectory(dir=root) as private:
        data = subprocess.check_output([python, "-B", script, "--describe"], env={
            "PYTHONPATH": os.pathsep.join((str(python.parents[1] / "lib/pal-native"), str(site))),
            "PAL_PLUGIN_STATE": private,
        })
    (folder / "sidecar.json").write_bytes(data)
    return folder
