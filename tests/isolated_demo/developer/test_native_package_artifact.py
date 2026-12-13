"""Compare bounded native package admission with the pinned Python installer."""
import hashlib
import json
import os
import subprocess
import sys
from textwrap import dedent
import zipfile

import pytest

from tests.isolated_demo.developer.test_native_independent_legacy_wire import legacy_root  # noqa: F401
from tests.isolated_demo.developer.test_native_lr_projection import build  # noqa: F401


def make_archive(root, *, provider=False, wheel=False, change=None):
    kind = "provider" if provider else "plugin"
    payload = {
        f"host/{kind}.toml": (
            f'{kind}_id="demo"\nversion="1.0"\nentrypoint="demo.runtime"\nlifecycle_protocol="raii.v1"\n'
        ).encode(),
        "host/demo/runtime.py": b"# test runtime\n",
        "hooks.py": b"raise RuntimeError('admission must never execute hooks')\n",
    }
    manifest = dict(protocol="pal.install.v1", id="demo", kind=kind, version="1.0",
                    hooks="hooks.py", python="venv" if wheel else "host", wheel=None)
    if wheel:
        backend = root / "demo-1.0-py3-none-any.whl"
        with zipfile.ZipFile(backend, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("demo/__init__.py", b"")
            archive.writestr("demo-1.0.dist-info/METADATA", b"Metadata-Version: 2.1\r\nName: demo\r\nVersion: 1.0\r\n")
        payload[backend.name] = backend.read_bytes()
        manifest["wheel"] = backend.name
    if change:
        change(payload, manifest)
    manifest["files"] = {k: hashlib.sha256(v).hexdigest() for k, v in payload.items()}
    archive = root / "demo.palpkg"
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as output:
        output.writestr("package.json", json.dumps(manifest))
        for name, value in payload.items():
            output.writestr(name, value)
    return archive


def native(build, *args):
    return json.loads(subprocess.check_output([build / "native_package_job_driver", *args], text=True, timeout=15))


def oracle(legacy_root, archive, destination):
    script = dedent("""
        import sys, json
        from pathlib import Path
        sys.path.insert(0, sys.argv[1])
        from pal.packages.archive import unpack
        from pal.packages.process import PackageError

        try:
            artifact = unpack(Path(sys.argv[2]), Path(sys.argv[3]))
        except PackageError as exc:
            print(json.dumps({"error": str(exc)}))
        else:
            doc = artifact.manifest
            print(json.dumps(dict(id=artifact.package_id, kind=artifact.kind, version=doc["version"],
                                  sha256=artifact.sha256, entries=len(doc["files"]) + 1,
                                  wheel=doc.get("wheel") or "", hooks=doc.get("hooks") or "")))
    """)
    return json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", script, str(legacy_root / "src"), archive, destination], text=True, timeout=20,
    ))


@pytest.mark.parametrize("provider", [True, False])
@pytest.mark.parametrize("wheel", [True, False])
def test_package_archive_and_cached_snapshot(build, legacy_root, tmp_path, provider, wheel):
    archive = make_archive(tmp_path, provider=provider, wheel=wheel)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    folder = tmp_path / "packages/artifacts" / digest
    expected = oracle(legacy_root, archive, folder)
    assert "error" not in expected
    assert native(build, "archive", archive) == expected
    assert native(build, "cache", tmp_path, expected["kind"], "demo", folder, digest) == expected


@pytest.mark.parametrize("change", [
    lambda files, doc: doc.update(protocol="unknown"),
    lambda files, doc: doc.update(id="other"),
    lambda files, doc: doc.update(hooks="../hooks.py"),
    lambda files, doc: doc.update(python="venv"),
    lambda files, doc: files.update({"host/plugin.toml": files["host/plugin.toml"].replace(b"raii.v1", b"old")}),
    lambda files, doc: files.pop("host/demo/runtime.py"),
])
def test_package_manifest_failure_matches_legacy(build, legacy_root, tmp_path, change):
    archive = make_archive(tmp_path, change=change)
    expected = oracle(legacy_root, archive, tmp_path / "oracle")
    assert native(build, "archive", archive)["error"] == expected["error"]


@pytest.mark.parametrize("mutation", ["file", "extra", "link", "fifo", "directory", "id", "kind", "digest", "root"])
def test_cache_must_match_the_original_request(build, tmp_path, mutation):
    archive = make_archive(tmp_path)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    folder = tmp_path / "packages/artifacts" / digest
    with zipfile.ZipFile(archive) as package:
        package.extractall(folder)
    name, kind = "demo", "plugin"
    if mutation == "file":
        (folder / "hooks.py").write_text("changed")
    elif mutation == "extra":
        (folder / "unexpected").touch()
    elif mutation == "link":
        (folder / "hooks.py").rename(tmp_path / "original")
        (folder / "hooks.py").symlink_to(tmp_path / "original")
    elif mutation == "fifo":
        os.mkfifo(folder / "extra")
    elif mutation == "directory":
        (folder / "host").rename(tmp_path / "outside")
        (folder / "host").symlink_to(tmp_path / "outside")
    elif mutation == "id":
        name = "other"
    elif mutation == "kind":
        kind = "provider"
    elif mutation == "digest":
        digest = "a" * 64
    else:
        folder = folder.rename(tmp_path / "other")
    assert "error" in native(build, "cache", tmp_path, kind, name, folder, digest)


def test_cache_publication_and_repair(build, tmp_path):
    archive = make_archive(tmp_path, wheel=True)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    root = tmp_path / "runtime"
    root.mkdir()
    folder = root / "packages/artifacts" / digest
    expected = native(build, "archive", archive)
    assert "error" not in expected
    assert native(build, "admit", root, archive) == expected
    inode = folder.stat().st_ino
    assert native(build, "admit", root, archive) == expected
    assert folder.stat().st_ino == inode
    assert native(build, "cache", root, "plugin", "demo", folder, digest) == expected
    for corruption in ("incomplete", "different"):
        manifest = folder / "package.json"
        if corruption == "incomplete":
            manifest.write_text("{")
        else:
            alternate = json.loads(manifest.read_bytes())
            (folder / "hooks.py").write_bytes(b"changed")
            alternate["files"]["hooks.py"] = hashlib.sha256(b"changed").hexdigest()
            manifest.write_text(json.dumps(alternate))
        assert native(build, "admit", root, archive) == expected
        assert not list(folder.parent.glob(".unpack-*"))
        with zipfile.ZipFile(archive) as source:
            for member in source.namelist():
                assert (folder / member).read_bytes() == source.read(member)


@pytest.mark.parametrize("entry", ["/absolute", "../bad", "host/../bad", "host", "host/demo/runtime.py", "symlink"])
def test_invalid_archive_never_publishes(build, tmp_path, entry):
    archive = make_archive(tmp_path)
    with zipfile.ZipFile(archive, "a") as output:
        if entry == "symlink":
            info = zipfile.ZipInfo(entry)
            info.external_attr = 0o120777 << 16
            output.writestr(info, "package.json")
        elif entry == "host/demo/runtime.py":
            with pytest.warns(UserWarning, match="Duplicate name"):
                output.writestr(entry, "duplicate")
        else:
            output.writestr(entry, "invalid")
    assert "error" in native(build, "admit", tmp_path, archive)
    assert not (tmp_path / "packages").exists()


def test_cache_rejects_link_at_digest(build, tmp_path):
    archive = make_archive(tmp_path)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    cache = tmp_path / "packages/artifacts"
    cache.mkdir(parents=True)
    external = tmp_path / "external"
    external.mkdir()
    (cache / digest).symlink_to(external)
    assert "error" in native(build, "admit", tmp_path, archive)
    assert not list(external.iterdir())
    assert (cache / digest).is_symlink()


@pytest.mark.parametrize("problem", ["wrong_version", "missing", "duplicate"])
def test_wheel_failure_matches_legacy(build, legacy_root, tmp_path, problem):
    import io

    def change(payload, manifest):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            archive.writestr("demo.py", "")
            if problem != "missing":
                archive.writestr("demo.dist-info/METADATA", "Version: 2.0\n")
            if problem == "duplicate":
                archive.writestr("other.dist-info/METADATA", "Version: 1.0\n")
        payload[manifest["wheel"]] = data.getvalue()

    archive = make_archive(tmp_path, wheel=True, change=change)
    expected = oracle(legacy_root, archive, tmp_path / "oracle")
    assert native(build, "archive", archive)["error"] == expected["error"]


def test_non_ascii_host_resource(build, legacy_root, tmp_path):
    archive = make_archive(tmp_path, change=lambda files, _: files.update({"host/手册.md": b"demo"}))
    expected = oracle(legacy_root, archive, tmp_path / "oracle")
    assert native(build, "archive", archive) == expected
