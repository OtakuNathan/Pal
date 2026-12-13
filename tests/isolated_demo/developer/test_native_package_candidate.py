"""Real isolated wheel and hook preparation before generation publication."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from textwrap import dedent

import pytest

from tests.isolated_demo.developer.test_native_independent_legacy_wire import legacy_root  # noqa: F401
from tests.isolated_demo.developer.test_native_package_artifact import make_archive
from tests.isolated_demo.developer.test_native_lr_projection import build  # noqa: F401
from tests.isolated_demo.developer.test_native_package_job import _installed_source
from tests.test_package_installation import package, wheel


def prepare(build, root, archive):
    root.mkdir(exist_ok=True)
    env = dict(os.environ, PYTHONHOME="/invalid", PYTHONPATH="/invalid", PIP_TARGET=str(root / "redirected"),
               PIP_INDEX_URL=(root / "empty-index").as_uri())
    raw = subprocess.check_output(
        [build / "native_package_job_driver", "candidate", root, sys.executable, _installed_source(), archive],
        env=env, text=True, timeout=60,
    )
    return json.loads(raw)


def test_candidate_isolates_repeated_wheels_and_discards_failed_generation(build, tmp_path):
    root = tmp_path / "runtime"
    name = "pal_native_isolated_test"
    backend = wheel(tmp_path, name, "1.0")
    hooks = dedent("""
        import json, os, sys
        from pathlib import Path

        def observed(context, stage):
            root = Path(context["runtime_root"])
            record = json.loads((root / "packages/records/plugin-demo.json").read_text())
            assert record["stage"] == stage and record["status"] == "running"
            assert Path(context["package_dir"], "package.json").is_file()
            assert Path(context["target_dir"]) == root / "plugins/community/demo"
            assert "PYTHONPATH" not in os.environ and "PYTHONHOME" not in os.environ
            return root

        def check(context):
            observed(context, "check")
            assert sys.executable != context["python_executable"]
            assert not Path(context["python_executable"]).exists()
            return {"ok": True}

        def prepare(context):
            observed(context, "prepare")
            assert sys.executable == context["python_executable"]
            assert sys.prefix == os.environ["VIRTUAL_ENV"] != sys.base_prefix
            return {"ok": True, "python": sys.executable}

        def verify(context):
            root = observed(context, "verify")
            import pal_native_isolated_test as backend
            if (root / "fail").is_file():
                return {"ok": False, "detail": "verification rejected"}
            return {"ok": True, "version": backend.VERSION}
    """)
    archive = package(tmp_path, backend=backend, hooks=hooks)
    first = prepare(build, root, archive)
    assert first.get("stage") == "publish" and first["status"] == "running", first
    env = Path(first["environment"])
    assert first["prepare_result"]["python"] == str(env / "bin/python")
    assert first["verify_result"] == {"ok": True, "version": "1.0"}
    assert (env / ".wheel-installed").read_text() == hashlib.sha256(archive.read_bytes()).hexdigest()
    sentinel = env / "live-sidecar"
    sentinel.touch()
    second = prepare(build, root, archive)
    assert second["environment"] != first["environment"]
    assert second["verify_result"] == first["verify_result"]
    (root / "fail").touch()
    result = prepare(build, root, archive)
    assert "verification rejected" in result["error"]
    record = json.loads((root / "packages/records/plugin-demo.json").read_text())
    assert record["stage"] == "verify" and record["status"] == "failed"
    assert not Path(record["environment"]).exists()
    assert set(env.parent.iterdir()) == {env, Path(second["environment"])}
    assert sentinel.exists() and not (root / "redirected").exists()
    assert not (root / "plugins/community/demo").exists()
    assert subprocess.check_output(
        [env / "bin/python", "-I", "-c", f"import {name}; print({name}.VERSION)"], text=True,
    ).strip() == "1.0"


def test_candidate_failed_pip_does_not_publish(build, tmp_path):
    root = tmp_path / "runtime"
    backend = wheel(tmp_path, "bad_backend", "1.0", requirements=["missing_dep @ file:///nonexistent/missing_dep-1.0-py3-none-any.whl"])
    result = prepare(build, root, package(tmp_path, backend=backend))
    assert "pip install failed" in result["error"]
    record = json.loads((root / "packages/records/plugin-demo.json").read_text())
    assert record["stage"] == "install" and record["status"] == "failed"
    assert not Path(record["environment"]).exists() and not (root / "plugins/community/demo").exists()


@pytest.mark.parametrize("blocked", ["builtin", "removing", "target-link"])
def test_candidate_refuses_conflict_before_hooks(build, tmp_path, blocked):
    root = tmp_path / "runtime"
    root.mkdir()
    name = "checklist" if blocked == "builtin" else "demo"
    if blocked == "removing":
        path = root / "packages/records/plugin-demo.json"
        path.parent.mkdir(parents=True)
        path.write_text('{"status":"cleanup_failed"}')
    elif blocked == "target-link":
        path = root / "plugins/community/demo"
        path.parent.mkdir(parents=True)
        path.symlink_to(tmp_path)
    hooks = 'def check(context):\n    from pathlib import Path\n    Path(context["runtime_root"], "called").touch()\n    return {"ok": True}\n'
    result = prepare(build, root, package(tmp_path, name, hooks=hooks))
    assert "error" in result and not (root / "called").exists()
    if blocked == "removing":
        assert json.loads(path.read_text()) == {"status": "cleanup_failed"}


@pytest.mark.parametrize("provider", [True, False])
def test_prepublication_matches_legacy(build, legacy_root, tmp_path, provider):
    def instrument(files, manifest):
        files["hooks.py"] = dedent("""
            from pathlib import Path
            def check(context):
                assert Path(context["package_dir"], "package.json").is_file()
                return {"ok": True}
            def prepare(context):
                return {"ok": True, "target": Path(context["target_dir"]).name}
            def verify(context):
                return {"ok": True, "fields": sorted(context)}
        """).encode()

    archive = make_archive(tmp_path, provider=provider, change=instrument)
    source = dedent("""
        import json, sys
        from pathlib import Path
        sys.path.insert(0, sys.argv[1])
        from pal.packages.service import PackageService
        class Capture(PackageService):
            def _publish(self, source, target, record):
                assert not target.exists()
                print(json.dumps(record))
        Capture(Path(sys.argv[2])).install(Path(sys.argv[3]))
    """)
    oracle, root = tmp_path / "old", tmp_path / "new"
    expected = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", source, str(legacy_root / "src"), oracle, archive],
        text=True, timeout=30,
    ))
    actual = prepare(build, root, archive)
    for receipt, runtime in ((expected, oracle), (actual, root)):
        assert receipt["stage"] == "publish" and receipt["status"] == "running"
        assert receipt.pop("updated_at") > 0
        receipt["artifact"] = str(Path(receipt["artifact"]).relative_to(runtime))
    assert actual == expected
