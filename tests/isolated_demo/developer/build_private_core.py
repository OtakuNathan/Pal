"""Build the optional offline CPython 3.13 Memcheck wheel. Never installs it."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import sysconfig
import tarfile
import tomllib
import zipfile

SDIST = "1e740886083ff95530d694e6a3f09ed914bcf92a496d16acd307c6c3484fc36d"
VERSION = "2.50.5+pal.2"
MEMBERS = """\
        #[cfg(all(Py_3_13, not(any(Py_3_14, PyPy, GraalPy, Py_LIMITED_API))))]
        if !self.member_defs.is_empty() {
            // CPython 3.13 copies these entries during PyType_FromSpec.
            // Keep the terminated vector alive in the builder until that call returns.
            unsafe {
                self.member_defs.push(core::mem::zeroed());
                let members = self.member_defs.as_mut_ptr();
                self.push_slot(ffi::Py_tp_members, members.cast());
            }
        }
        #[cfg(not(all(Py_3_13, not(any(Py_3_14, PyPy, GraalPy, Py_LIMITED_API)))))]
        {
            let member_defs = core::mem::take(&mut self.member_defs);
            unsafe { self.push_raw_vec_slot(ffi::Py_tp_members, member_defs) };
        }

"""


def unpack(source, checksum, destination):
    data = source.read_bytes()
    if hashlib.sha256(data).hexdigest() != checksum:
        raise ValueError(f"Unexpected archive hash for {source}")
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        archive.extractall(destination, filter="data")


def replace(path, before, after):
    text = path.read_text()
    if text.count(before) != 1:
        raise ValueError(f"Unexpected source in {path}")
    path.write_text(text.replace(before, after))


def build(sdist, crates, root):
    if (platform.python_implementation() != "CPython" or sys.version_info[:2] != (3, 13)
            or sys.platform != "linux" or platform.machine() != "x86_64"
            or sysconfig.get_config_var("Py_GIL_DISABLED") or sysconfig.get_config_var("Py_DEBUG")):
        raise RuntimeError("Requires Linux x86-64 release CPython 3.13 with GIL")
    root.mkdir()
    unpack(sdist, SDIST, root)
    source = root / "pydantic_core-2.50.5"
    vendor = root / "vendor"
    lock = source / "Cargo.lock"
    for package in tomllib.loads(lock.read_text())["package"]:
        if "source" not in package:
            continue
        name = f"{package['name']}-{package['version']}"
        checksum = package["checksum"]
        unpack(crates / f"{name}.crate", checksum, vendor)
        directory = vendor / name
        files = {str(p.relative_to(directory)): hashlib.sha256(p.read_bytes()).hexdigest()
                 for p in directory.rglob("*") if p.is_file()}
        (directory / ".cargo-checksum.json").write_text(json.dumps(dict(files=files, package=checksum)))

    pyo3 = root / "pyo3"
    (vendor / "pyo3-0.30.1").rename(pyo3)
    replace(pyo3 / "src/pyclass/create_type_object.rs", """\
        let member_defs = core::mem::take(&mut self.member_defs);
        // Safety: Py_tp_members expects a raw vec of PyMemberDef
        unsafe { self.push_raw_vec_slot(ffi::Py_tp_members, member_defs) };

""", MEMBERS)
    replace(lock, 'source = "registry+https://github.com/rust-lang/crates.io-index"\n'
            'checksum = "229ca13b8a15bb0d1487b81ab975bfcd97513416499a8312011b6036e42e0de4"\n', "")
    # Preserve the exact extension API version checked by Pydantic. Give the
    # distribution a distinct local version and ship the PyO3 MIT notice.
    shutil.copyfile(pyo3 / "LICENSE-MIT", source / "LICENSE-PYO3")
    replace(source / "pyproject.toml", "license-files = ['LICENSE']", "license-files = ['LICENSE', 'LICENSE-PYO3']")
    replace(source / "pyproject.toml", "dynamic = ['readme', 'version']", f"version = '{VERSION}'\ndynamic = ['readme']")
    home = root / "cargo"
    home.mkdir()
    (home / "config.toml").write_text(
        '[source.crates-io]\nreplace-with = "local"\n[source.local]\n'
        f'directory = {json.dumps(str(vendor))}\n[patch.crates-io]\n'
        f'pyo3 = {{ path = {json.dumps(str(pyo3))} }}\n')
    out = root / "wheels"
    # Preserve upstream frame pointers while removing build host paths.
    flags = ["-C", "force-frame-pointers=yes", f"--remap-path-prefix={root}=/pal-build"]
    env = dict(os.environ, CARGO_HOME=str(home), CARGO_NET_OFFLINE="true",
               CARGO_ENCODED_RUSTFLAGS="\x1f".join(flags), CARGO_TARGET_DIR=str(root / "target"),
               SOURCE_DATE_EPOCH="1704067200", PYO3_PYTHON=sys.executable)
    subprocess.run(["maturin", "build", "--locked", "--offline", "--release", "-j", "8",
                    "--interpreter", sys.executable, "--out", str(out)], cwd=source, env=env, check=True)
    wheel, = out.glob("*.whl")
    with zipfile.ZipFile(wheel) as archive:
        metadata, = (p for p in archive.namelist() if p.endswith(".dist-info/METADATA"))
        if (f"Version: {VERSION}" not in archive.read(metadata).decode().splitlines()
                or not any(p.endswith("/LICENSE-PYO3") for p in archive.namelist())
                or f"-{VERSION}-cp313-cp313-" not in wheel.name):
            raise ValueError("Unexpected wheel metadata, ABI or license")
    digest = hashlib.sha256(wheel.read_bytes()).hexdigest()
    (root / "requirements.txt").write_text(f"pydantic-core=={VERSION} --hash=sha256:{digest}\n")
    print(digest, wheel)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdist", type=Path)
    parser.add_argument("crates", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    build(args.sdist, args.crates, args.output.resolve())
