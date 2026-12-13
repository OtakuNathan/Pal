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


def publish(build, root, source, mode):
    root.mkdir(exist_ok=True)
    raw = subprocess.check_output(
        [build / "native_package_job_driver", "publish", root, sys.executable,
         _installed_source(), source, mode], text=True, timeout=30,
    )
    return json.loads(raw)


def host_archive(tmp_path, provider=False):
    def host(payload, manifest):
        del payload["hooks.py"]
        manifest["hooks"] = None
    return make_archive(tmp_path, provider=provider, change=host)


@pytest.mark.parametrize("kind", ["plugin", "provider"])
def test_publication_and_cached_reinstall_match_legacy(build, legacy_root, tmp_path, kind):
    archive = host_archive(tmp_path, kind == "provider")
    root, oracle = tmp_path / "new", tmp_path / "old"
    script = dedent("""
        import contextlib, json, sys
        from pathlib import Path
        sys.path.insert(0, sys.argv[1])
        from pal.packages.service import PackageService
        class Activation:
            def gate(self):
                return contextlib.nullcontext()
            def before(self, kind, name):
                return None
            def after(self, kind, name, state):
                return "installed_inactive"
        service = PackageService(Path(sys.argv[2]), activation=Activation())
        print(json.dumps([service.install(Path(sys.argv[3])), service.prepare('demo', kind=sys.argv[4])]))
    """)
    expected = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", script, legacy_root / "src", oracle, archive, kind], text=True, timeout=30,
    ))
    target = Path("plugins/community/demo" if kind == "plugin" else "channel/providers/demo")
    for source, mode, legacy in zip((archive, kind), ("disabled", "inactive"), expected, strict=True):
        result = publish(build, root, source, mode)
        assert result["events"] == ["withdraw", "activate", "release"]
        record = result["record"]
        assert record == json.loads((root / f"packages/records/{kind}-demo.json").read_text())
        for data, base in ((record, root), (legacy, oracle)):
            assert data.pop("updated_at") > 0
            data["artifact"] = str(Path(data["artifact"]).relative_to(base))
        assert record == legacy
        assert (root / target / ".pal-package.json").read_bytes() == (oracle / target / ".pal-package.json").read_bytes()
    assert publish(build, root, kind, "active")["record"]["activation"] == "attached"


@pytest.mark.parametrize("prior", [True, False])
@pytest.mark.parametrize("mode", ["refuse", "failure", "cleanup", "restore", "stop", "late"])
def test_publication_failure_and_cancellation(build, tmp_path, prior, mode):
    archive = host_archive(tmp_path)
    root = tmp_path / "runtime"
    target = root / "plugins/community/demo"
    if prior:
        target.mkdir(parents=True)
        (target / "original").touch()
    result = publish(build, root, archive, mode)
    record = json.loads((root / "packages/records/plugin-demo.json").read_text())
    if mode == "late":
        assert result["record"] == record and record["status"] == "ready"
        assert record["activation"] == ("installed_inactive" if prior else "attached")
    else:
        assert result["error"] == record["error"] and record["status"] == "failed"
    retained = mode in ("cleanup", "late")
    assert (target / ".pal-package.json").exists() == retained
    assert (target / "original").exists() == (prior and not retained)
    backups = list((root / "packages/previous/plugin/demo").iterdir())
    assert len(backups) == int(prior and retained)
    if backups:
        assert (backups[0] / "original").is_file()
    effects = ["withdraw"]
    if mode not in ("refuse", "stop"):
        effects.append("activate")
        if mode != "late":
            effects.append("cleanup")
    if mode in ("failure", "restore", "stop"):
        effects.append("restore")
    assert result["events"] == [*effects, "release"]
    if mode == "cleanup":
        assert "cleanup failed" in result["error"] and "installed files retained" in result["error"]
    if mode == "restore":
        assert "restore failed" in result["error"]


def test_publication_record_failure_retains_activated_files(build, tmp_path):
    root = tmp_path / "runtime"
    result = publish(build, root, host_archive(tmp_path), "record")
    assert result["events"] == ["withdraw", "activate", "release"]
    assert "Activated, final package record unavailable" in result["error"]
    assert (root / "plugins/community/demo/.pal-package.json").is_file()
    assert (root / "packages/records/plugin-demo.json").is_dir()


def test_legacy_wheel_publication_matches_pinned_installer(build, tmp_path, legacy_root):
    from datetime import datetime
    from tests.test_provider_install import _write_provider_wheel

    wheel_file = tmp_path / "example.whl"
    _write_provider_wheel(wheel_file, extra_members={"pal_provider_example/__pycache__/unused.pyc": "ignored"})
    root, oracle = tmp_path / "new", tmp_path / "old"
    script = dedent("""
        import contextlib, json, sys
        from pathlib import Path
        sys.path.insert(0, sys.argv[1])
        from pal.packages.service import PackageService
        class Activation:
            def gate(self):
                return contextlib.nullcontext()
            def before(self, kind, name):
                return None
            def after(self, kind, name, state):
                return 'attached'
        print(json.dumps(PackageService(Path(sys.argv[2]), activation=Activation()).install(Path(sys.argv[3]))))
    """)
    legacy = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", script, legacy_root / "src", oracle, wheel_file], text=True, timeout=20,
    ))
    result = publish(build, root, wheel_file, "active")
    assert result["events"] == ["withdraw", "activate", "release"]
    actual = result["record"]
    receipts = []
    for record, base in ((legacy, oracle), (actual, root)):
        assert record.pop("updated_at") > 0
        folder = base / "channel/providers/example"
        assert not (folder / "__pycache__").exists()
        assert not (folder / "METADATA").exists()
        assert (folder / "helper.py").read_text() == "VALUE = 1\n"
        receipt = json.loads((folder / ".pal-provider-install.json").read_text())
        assert datetime.fromisoformat(receipt.pop("installed_at")).tzinfo is not None
        receipts.append((receipt, json.loads((folder / ".pal-package.json").read_text())))
    assert receipts[0] == receipts[1] and actual == legacy


@pytest.mark.parametrize("change", [{"metadata_version": "99"}, {"extra_members": {"../outside": "bad"}}])
def test_provider_wheel_rejection_precedes_switch(build, tmp_path, change):
    from tests.test_provider_install import _write_provider_wheel

    wheel_file = tmp_path / "example.whl"
    _write_provider_wheel(wheel_file, **change)
    root = tmp_path / "new"
    result = publish(build, root, wheel_file, "active")
    assert "error" in result and result["events"] == []
    assert not (root / "channel/providers/example").exists()
