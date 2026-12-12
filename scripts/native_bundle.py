"""Pair an installed NativeBootstrap tree with one platform and CLI wheel.

Run on a trusted build or unpacked release. The inventory detects mixed or
damaged components. It is not a signature or a trust anchor for downloads.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import sysconfig


def digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(prefix: Path, wheel: Path) -> dict:
    binary = prefix / "bin/pal-native"
    libraries = prefix / "lib/pal-native"
    if binary.is_symlink() or not binary.is_file():
        raise ValueError("missing native executable")
    for folder in (prefix, binary.parent, libraries.parent, libraries):
        if folder.is_symlink() or not folder.is_dir():
            raise ValueError(f"invalid native directory: {folder}")
    files = {}
    for path in (binary, *sorted(libraries.iterdir())):
        if not path.is_file() or path.resolve().parent != path.parent.resolve():
            raise ValueError(f"invalid native component: {path}")
        if path.is_symlink() and Path(path.readlink()).name != str(path.readlink()):
            raise ValueError(f"non-relocatable native link: {path}")
        files[path.relative_to(prefix).as_posix()] = {
            "sha256": digest(path),
            "link": str(path.readlink()) if path.is_symlink() else None,
        }
    for image in ("libpal_native_python_channel_image", "pal_model_common_strategies",
                  "pal_model_openai_completion", "pal_model_openai_response",
                  "pal_model_anthropic_messages", "pal_model_gemini_interactions"):
        if not (libraries / (image + ".so")).is_file():
            raise ValueError(f"missing native image: {image}")
    return {"schema": 1, "system": platform.system(), "machine": platform.machine(),
            "python_abi": sysconfig.get_config_var("SOABI"), "wheel": wheel.name,
            "wheel_sha256": digest(wheel), "files": files}


def check_commands(prefix: Path) -> None:
    help_text = subprocess.run([prefix / "bin/pal-native", "--help"], check=True,
                               capture_output=True, text=True, timeout=30).stdout
    if not all(f"pal-native {name} " in help_text for name in ("run", "eval-tools")):
        raise ValueError("native executable lacks resident or evaluation command")


def stage(build: Path, bundle: Path, wheel: Path) -> None:
    config = {}
    for line in (build / "CMakeCache.txt").read_text().splitlines():
        if line.startswith(("PAL_NATIVE_", "CMAKE_BUILD_TYPE:", "CMAKE_HOME_DIRECTORY:")):
            key, _, value = line.partition("=")
            config[key.partition(":")[0]] = value
    source = Path(__file__).resolve().parents[1] / "experiments/native_core"
    if Path(config["CMAKE_HOME_DIRECTORY"]).resolve() != source:
        raise ValueError("native build belongs to another source checkout")
    if config["CMAKE_BUILD_TYPE"] != "Release" or any(
        config.get(key) != "ON" for key in ("PAL_NATIVE_MODEL_NOEXCEPT", "PAL_NATIVE_LEASE_CHECKING",
                                            "PAL_NATIVE_BUILD_BOOTSTRAP", "PAL_NATIVE_BUILD_CHANNEL_LANGUAGE_EDGE")
    ):
        raise ValueError("expected Release NativeBootstrap with checked Lease, no-exception model and language image")
    abi = subprocess.check_output([config["PAL_NATIVE_PYTHON_EXECUTABLE"], "-I", "-c",
                                   "import sysconfig; print(sysconfig.get_config_var('SOABI'))"], text=True).strip()
    if abi != sysconfig.get_config_var("SOABI"):
        raise ValueError("native build and CLI Python ABIs differ")
    subprocess.run(["cmake", "--build", build, "--target", "pal-native-bundle",
                    "--parallel", "3"], check=True)
    prefix = bundle / "native"
    prefix.mkdir()
    subprocess.run(["cmake", "--install", build, "--component", "NativeBootstrap", "--prefix", prefix], check=True)
    manifest = inventory(prefix, wheel)
    check_commands(prefix)
    (bundle / "native.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    shutil.copy2(__file__, bundle / "native_bundle.py")
    # A partial extraction must not silently become a wheel-only install.
    installer = bundle / "install-pal.sh"
    source_text = installer.read_text()
    if source_text.count("\nnative_bundle=0\n") != 1:
        raise ValueError("native release installer marker is missing or ambiguous")
    installer.write_text(source_text.replace("\nnative_bundle=0\n", "\nnative_bundle=1\n"))


def verify(bundle: Path, wheel: Path, destination: Path | None = None) -> None:
    prefix = bundle / "native"
    expected = json.loads((bundle / "native.json").read_text())
    if inventory(prefix, wheel) != expected:
        raise ValueError("native bundle differs from wheel, platform, Python ABI or file inventory")
    check_commands(prefix)
    if destination is not None:
        shutil.copytree(prefix / "lib/pal-native", destination / "lib/pal-native", symlinks=True)
        shutil.copy2(prefix / "bin/pal-native", destination / "bin/pal-native")
        if inventory(destination, wheel) != expected:
            raise ValueError("installed native files differ from release")
        check_commands(destination)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    parser.add_argument("wheel", type=Path)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--build", type=Path)
    action.add_argument("--install", type=Path)
    args = parser.parse_args()
    if args.build:
        stage(args.build, args.bundle, args.wheel)
    else:
        verify(args.bundle, args.wheel, args.install)


if __name__ == "__main__":
    main()
