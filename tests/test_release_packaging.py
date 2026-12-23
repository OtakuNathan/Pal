from __future__ import annotations

import os
import subprocess
import tomllib
from pathlib import Path

import pytest


ROOT = Path(__file__).resolve().parents[1]


def test_main_test_extra_includes_its_test_runner() -> None:
    with (ROOT / "pyproject.toml").open("rb") as stream:
        project = dict(tomllib.load(stream).get("project") or {})

    test_dependencies = list(
        dict(project.get("optional-dependencies") or {}).get("test") or []
    )

    assert any(requirement.startswith("pytest>=") for requirement in test_dependencies)


def test_first_party_provider_projects_match_runtime_manifests() -> None:
    required_files = {
        "telegram": {
            "__init__.py",
            "provider.toml",
            "runtime.py",
            "endpoint.py",
            "interaction_store.py",
        },
        "websocket_bridge": {
            "__init__.py",
            "provider.toml",
            "runtime.py",
            "protocol.py",
            "sidecar.py",
            "sidecar_main.py",
        },
    }
    for provider_id, filenames in required_files.items():
        provider_root = ROOT / "providers" / provider_id
        with (provider_root / "pyproject.toml").open("rb") as stream:
            project = dict(tomllib.load(stream).get("project") or {})
        with (provider_root / "provider.toml").open("rb") as stream:
            manifest = tomllib.load(stream)
        assert manifest["provider_id"] == provider_id
        assert project["version"] == manifest["version"]
        assert project["name"].startswith("pal-channel-provider-")
        assert project["authors"] == [{"name": "Nathan Wu (OtakuNathan)"}]
        assert project["license"] == {"file": "LICENSE"}
        assert project["readme"] == "README.md"
        assert "License :: OSI Approved :: MIT License" in project["classifiers"]
        assert (provider_root / "LICENSE").is_file()
        assert filenames <= {path.name for path in provider_root.iterdir() if path.is_file()}
        assert tomllib.loads(
            (provider_root / "pyproject.toml").read_text(encoding="utf-8")
        )["tool"]["setuptools"]["include-package-data"] is False


def test_release_scripts_keep_providers_out_of_runtime_overlay() -> None:
    build_script = (ROOT / "scripts/build_package.sh").read_text(encoding="utf-8")
    install_script = (ROOT / "scripts/install_package.sh").read_text(encoding="utf-8")

    assert "build_provider_packages.sh" in build_script
    assert 'mkdir -p "$install_bundle_dir/providers"' in build_script
    assert '"$provider_dist_dir"/pal_channel_provider_*.whl' in build_script
    assert "websocket_overlay_dir" not in build_script
    assert "telegram_overlay_dir" not in build_script
    assert '"$pal_bin" provider install' in install_script
    assert '"$providers_dir"/pal_channel_provider_*.whl' in install_script


def test_installer_stops_active_service_before_replacing_virtualenv() -> None:
    installer = ROOT / "scripts/install_package.sh"
    source = installer.read_text(encoding="utf-8")

    assert source.index('systemctl --user stop "$service_name"') < source.index(
        '"$python_bin" -m venv --clear "$venv_dir"'
    )
    subprocess.run(["bash", "-n", str(installer)], check=True)


@pytest.mark.parametrize("overlay", ["none", "explicit", "old_bundle", "missing"])
def test_installer_requires_an_overlay_only_when_explicitly_requested(tmp_path, monkeypatch, overlay):
    installer = tmp_path / "install-pal.sh"
    installer.write_text((ROOT / "scripts/install_package.sh").read_text())
    (tmp_path / "pal_v2-test.whl").write_bytes(b"fixture")
    # Stop at the Python prerequisite check, before any installation or setup.
    # Force the same branch on Linux and macOS without touching host services.
    commands = tmp_path / "commands"
    commands.mkdir()
    uname = commands / "uname"
    uname.write_text("#!/bin/sh\nprintf 'Linux\\n'\n")
    uname.chmod(0o755)
    python = commands / "python-probe"
    python.write_text("#!/bin/sh\nprintf 'reached-python-check\\n'\nexit 41\n")
    python.chmod(0o755)
    monkeypatch.setenv("PAL_PYTHON", str(python))
    monkeypatch.setenv("PATH", str(commands) + ":" + os.environ["PATH"])
    args = ["bash", str(installer), "--no-service-restart", "--no-providers",
            "--runtime-root", str(tmp_path / "runtime"),
            "--install-root", str(tmp_path / "install"), "--bin-dir", str(tmp_path / "bin")]
    if overlay == "old_bundle":
        # A stale archive beside the installer must not be implicitly installed.
        (tmp_path / "pal_v2-runtime-root-overlay.tar.gz").mkdir()
    elif overlay in {"explicit", "missing"}:
        path = tmp_path / "custom.tar.gz"
        if overlay == "explicit":
            path.write_bytes(b"fixture")
        args.extend(["--overlay", str(path)])
    result = subprocess.run(args, capture_output=True, text=True, timeout=10)
    if overlay == "missing":
        assert result.returncode == 1
        assert "runtime-root overlay does not exist" in result.stderr
        assert "reached-python-check" not in result.stdout
    else:
        assert result.returncode == 41, result.stderr
        assert "reached-python-check" in result.stdout
    assert not (tmp_path / "install").exists()


def _native_fixture(tmp_path):
    prefix = tmp_path / "native"
    binary = prefix / "bin/pal-native"
    binary.parent.mkdir(parents=True)
    binary.write_bytes(b"fixture")
    libraries = prefix / "lib/pal-native"
    libraries.mkdir(parents=True)
    for name in ("_pal_bunshin_guards", "_pal_artifact_metadata", "_pal_execution_approval", "_pal_execution_logical", "_pal_execution_process", "_pal_checklist", "_pal_plugin_manager", "_pal_sidecar",
                 "libpal_native_python_channel_image", "sqlite_vec_l3", "dreaming", "_pal_dreaming", "vec0", "pal_model_common_strategies",
                 "pal_model_default_assembly", "pal_model_chatgpt_assembly",
                 "pal_model_deepseek_assembly", "pal_model_gemini_assembly",
                 "pal_model_openai_completion", "pal_model_openai_response",
                 "pal_model_anthropic_messages", "pal_model_gemini_interactions"):
        (libraries / (name + ".so")).write_bytes(b"image")
    link = libraries / "link.so"
    link.symlink_to("pal_model_common_strategies.so")
    wheel = tmp_path / "pal_v2-test.whl"
    wheel.write_bytes(b"wheel")
    return prefix, binary, libraries, link, wheel


def test_native_release_detects_component_and_wheel_changes_before_install(tmp_path, monkeypatch):
    import json
    from scripts import native_bundle

    prefix, binary, libraries, link, wheel = _native_fixture(tmp_path)
    manifest = native_bundle.inventory(prefix, wheel)
    (tmp_path / "native.json").write_text(json.dumps(manifest))
    checked = []
    monkeypatch.setattr(native_bundle, "check_commands", checked.append)
    venv = tmp_path / "venv"
    (venv / "bin").mkdir(parents=True)
    native_bundle.verify(tmp_path, wheel, venv)
    assert checked == [prefix, venv]
    assert (venv / "lib/pal-native/link.so").readlink() == link.readlink()
    checked.clear()
    for path in (wheel, binary, libraries / "_pal_bunshin_guards.so", libraries / "_pal_artifact_metadata.so", libraries / "_pal_execution_approval.so", libraries / "_pal_execution_logical.so", libraries / "_pal_execution_process.so",
                 libraries / "_pal_sidecar.so", libraries / "_pal_checklist.so", libraries / "_pal_plugin_manager.so",
                 libraries / "dreaming.so", libraries / "_pal_dreaming.so", libraries / "sqlite_vec_l3.so",
                 libraries / "pal_model_openai_response.so"):
        original = path.read_bytes()
        path.write_bytes(b"changed")
        with pytest.raises(ValueError, match="differs"):
            native_bundle.verify(tmp_path, wheel)
        path.write_bytes(original)
    link.unlink()
    link.symlink_to(wheel)
    with pytest.raises(ValueError, match="invalid native component"):
        native_bundle.verify(tmp_path, wheel)
    assert not checked


def test_incomplete_native_install_fails_before_touching_environment(tmp_path):
    import shutil
    import sys

    for name in ("install_package.sh", "native_bundle.py"):
        shutil.copy2(ROOT / "scripts" / name, tmp_path)
    (tmp_path / "native.json").write_text("{}")
    (tmp_path / "pal_v2-test.whl").touch()
    install = tmp_path / "existing"
    marker = install / "venv/marker"
    marker.parent.mkdir(parents=True)
    marker.write_text("intact")
    commands = tmp_path / "commands"
    commands.mkdir()
    for name, body in (("uname", "echo Linux"), ("systemctl", 'touch "$PROBE"')):
        path = commands / name
        path.write_text("#!/bin/sh\n" + body + "\n")
        path.chmod(0o755)
    probe = tmp_path / "service-called"
    result = subprocess.run(["bash", str(tmp_path / "install_package.sh"), "--install-root", str(install),
                             "--runtime-root", str(tmp_path / "runtime"), "--bin-dir", str(tmp_path / "bin")],
                            env={**os.environ, "PAL_PYTHON": sys.executable, "PROBE": str(probe),
                                 "PATH": f"{commands}{os.pathsep}{os.environ['PATH']}"},
                            capture_output=True, text=True, timeout=10)
    assert result.returncode != 0 and "missing native executable" in result.stderr
    assert marker.read_text() == "intact"
    assert not probe.exists()


def test_failed_wheel_build_leaves_shared_build_and_metadata_intact(tmp_path):
    import shutil
    import sys

    scripts = tmp_path / "scripts"
    scripts.mkdir()
    shutil.copy2(ROOT / "scripts/build_package.sh", scripts)
    shutil.copy2(ROOT / "scripts/check_tool_scheduling.py", scripts)
    for name in ("pyproject.toml", "setup.py", "LICENSE", "README.md", "MANIFEST.in"):
        (tmp_path / name).touch()
    (tmp_path / "licenses").mkdir()
    (tmp_path / "python/pal").mkdir(parents=True)
    (tmp_path / "python/pal/__init__.py").touch()
    (tmp_path / "python/pal/execution").mkdir()
    (tmp_path / "python/pal/execution/native_core.json").write_text("{}")
    for marker in ("build/pins/keep", "python/pal_v2.egg-info/keep"):
        path = tmp_path / marker
        path.parent.mkdir(parents=True)
        path.write_text("untouched")
    # Intercept pip inside this disposable source tree. No package or index access.
    (tmp_path / "pip.py").write_text(
        "from pathlib import Path\nimport sys\n"
        "stage = Path(sys.argv[2])\n"
        "assert stage.resolve() != Path.cwd()\n"
        "assert (stage / 'python/pal/__init__.py').is_file()\n"
        "assert not (stage / 'python/pal_v2.egg-info').exists()\n"
        "Path('stage-path').write_text(str(stage))\n"
        "raise SystemExit(42)\n"
    )
    result = subprocess.run(["bash", str(scripts / "build_package.sh"), "--wheel-only"], cwd=tmp_path,
                            env={"PYTHON": sys.executable, "PATH": os.environ["PATH"], "TMPDIR": str(tmp_path)},
                            capture_output=True, text=True, timeout=15)
    assert result.returncode == 42, result.stderr
    assert not Path((tmp_path / "stage-path").read_text()).exists()
    for marker in ("build/pins/keep", "python/pal_v2.egg-info/keep"):
        assert (tmp_path / marker).read_text() == "untouched"


def test_optional_native_dependencies_are_exact_and_checked_before_copy(tmp_path, monkeypatch):
    import json
    import zipfile
    from scripts import native_bundle

    prefix, _, _, _, cli = _native_fixture(tmp_path)
    source = tmp_path / "reviewed"
    source.mkdir()
    with pytest.raises(ValueError, match="empty"):
        native_bundle.stage_dependencies(source, tmp_path)
    wheel = source / "sample-1-py3-none-any.whl"
    with zipfile.ZipFile(wheel, "w") as archive:
        archive.writestr("sample.py", "value = 1")
    native_bundle.stage_dependencies(source, tmp_path)
    dest = tmp_path / "dependencies" / wheel.name
    pins = {wheel.name: native_bundle.digest(wheel)}
    assert native_bundle.dependency_hashes(dest.parent) == pins
    manifest = native_bundle.inventory(prefix, cli, dependencies=dest.parent)
    assert manifest["dependencies"] == pins
    (tmp_path / "native.json").write_text(json.dumps(manifest))
    monkeypatch.setattr(native_bundle, "check_commands", lambda prefix: None)
    monkeypatch.setattr(subprocess, "check_output", lambda *a, **kw: "another digest\n")
    with pytest.raises(ValueError, match="receipts"):
        native_bundle.verify(tmp_path, cli, tmp_path / "venv")
    with dest.open("ab") as output:
        output.write(b"tampered")
    with pytest.raises(ValueError, match="differs"):
        native_bundle.verify(tmp_path, cli)
    dest.unlink()
    dest.symlink_to(wheel)
    with pytest.raises(ValueError, match="invalid"):
        native_bundle.verify(tmp_path, cli)


def test_optional_wheels_cannot_be_lost_in_a_wheel_only_build(tmp_path):
    result = subprocess.run(["bash", str(ROOT / "scripts/build_package.sh"), "--wheel-only"], text=True,
                            env={**os.environ, "PAL_NATIVE_RELEASE_BUILD": "",
                                 "PAL_NATIVE_RELEASE_WHEELS": str(tmp_path)}, capture_output=True)
    assert result.returncode == 1 and "cannot include native release inputs" in result.stderr


def test_default_packaging_requires_configured_native_build(tmp_path):
    import shutil

    scripts = tmp_path / "scripts"
    scripts.mkdir()
    script = scripts / "build_package.sh"
    shutil.copy2(ROOT / "scripts/build_package.sh", script)
    previous = tmp_path / "dist/pal_v2-install-bundle.tar.gz"
    previous.parent.mkdir()
    previous.write_bytes(b"previous release")
    result = subprocess.run(["bash", script], env={"PATH": os.environ["PATH"]},
                            capture_output=True, text=True, timeout=10)
    assert result.returncode == 1
    assert "PAL_NATIVE_RELEASE_BUILD" in result.stderr and "--wheel-only" in result.stderr
    assert previous.read_bytes() == b"previous release"


@pytest.mark.parametrize("assembly", ("default", "chatgpt", "deepseek", "gemini"))
def test_release_requires_every_builtin_assembly(tmp_path, assembly):
    from scripts import native_bundle

    prefix, _, libraries, _, wheel = _native_fixture(tmp_path)
    image = f"pal_model_{assembly}_assembly"
    (libraries / f"{image}.so").unlink()
    with pytest.raises(ValueError, match=f"missing native image: {image}"):
        native_bundle.inventory(prefix, wheel)
