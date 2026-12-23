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
import zipfile


def digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def dependency_hashes(directory: Path) -> dict[str, str]:
    """Only explicit wheel inputs are eligible. Never resolve from a wheelhouse."""
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError("invalid native dependency directory")
    result = {}
    for path in sorted(directory.iterdir()):
        if (path.is_symlink() or not path.is_file() or path.suffix != ".whl"
                or path.name.startswith(".") or not zipfile.is_zipfile(path)):
            raise ValueError(f"invalid native dependency wheel: {path}")
        result[path.name] = digest(path)
    if not result:
        raise ValueError("empty native dependency directory")
    return result


def stage_dependencies(source: Path, bundle: Path) -> None:
    hashes = dependency_hashes(source)
    target = bundle / "dependencies"
    target.mkdir()
    for name in hashes:
        shutil.copyfile(source / name, target / name)
    if dependency_hashes(target) != hashes:
        raise ValueError("native dependencies changed during staging")


def inventory(prefix: Path, wheel: Path, *, dependencies: Path | None = None) -> dict:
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
    telegram = prefix / "channel/providers/telegram"
    if telegram.exists():
        if telegram.is_symlink() or {p.name for p in telegram.iterdir()} != {"sidecar", "provider.toml", "LICENSE", "sidecar.json"}:
            raise ValueError("invalid Telegram stage")
        for path in sorted(telegram.iterdir()):
            if path.is_symlink() or not path.is_file():
                raise ValueError("invalid Telegram component")
            files[path.relative_to(prefix).as_posix()] = {"sha256": digest(path), "link": None}
        if not (telegram / "sidecar").stat().st_mode & 0o100:
            raise ValueError("Telegram sidecar is not executable")
    for image in ("_pal_bunshin_guards", "_pal_artifact_metadata", "_pal_execution_approval", "_pal_execution_logical", "_pal_execution_process", "_pal_checklist", "_pal_plugin_manager", "_pal_sidecar", "libpal_native_python_channel_image", "sqlite_vec_l3", "dreaming", "_pal_dreaming", "vec0", "pal_model_common_strategies",
                  "pal_model_default_assembly", "pal_model_chatgpt_assembly",
                  "pal_model_deepseek_assembly", "pal_model_gemini_assembly",
                  "pal_model_openai_completion", "pal_model_openai_response",
                  "pal_model_anthropic_messages", "pal_model_gemini_interactions"):
        if not (libraries / (image + ".so")).is_file():
            raise ValueError(f"missing native image: {image}")
    pins: dict[str, dict[str, str]] = {}
    if dependencies is not None and (dependencies.exists() or dependencies.is_symlink()):
        pins["dependencies"] = dependency_hashes(dependencies)
    return {**pins, "schema": 1, "system": platform.system(), "machine": platform.machine(),
            "python_abi": sysconfig.get_config_var("SOABI"), "wheel": wheel.name,
            "wheel_sha256": digest(wheel), "files": files}


def check_commands(prefix: Path) -> None:
    help_text = subprocess.run([prefix / "bin/pal-native", "--help"], check=True,
                               capture_output=True, text=True, timeout=30).stdout
    if not all(f"pal-native {name} " in help_text for name in ("run", "eval-tools")):
        raise ValueError("native executable lacks resident or evaluation command")

    probe = """
import importlib.util, json, sys
spec = importlib.util.spec_from_file_location("_pal_bunshin_guards", sys.argv[1])
guards = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guards)
if guards.ROLE_CHECKPOINT_AUTH_ENABLED != 6 or guards.ROLE_MEMORY_SOURCE_ENABLED != 1:
    raise SystemExit("incompatible Bunshin Manager contracts")
guards.RoleCheckpointAuthentication(6)
guards.RoleMemorySourceValidation(1, "")
spec = importlib.util.spec_from_file_location("_pal_artifact_metadata", sys.argv[2])
metadata = importlib.util.module_from_spec(spec)
spec.loader.exec_module(metadata)
if (metadata.ARTIFACT_READ_REPOSITORY_ENABLED, metadata.ARTIFACT_WRITE_REPOSITORY_ENABLED) != (1, 2):
    raise SystemExit("incompatible artifact metadata contracts")
if not callable(metadata.ArtifactReadRepository) or not callable(metadata.ArtifactWriteRepository):
    raise SystemExit("missing artifact metadata export")
spec = importlib.util.spec_from_file_location("_pal_execution_approval", sys.argv[3])
approval = importlib.util.module_from_spec(spec)
spec.loader.exec_module(approval)
if approval.EXECUTION_APPROVAL_VERSION != 4 or not callable(approval.ExecutionApproval):
    raise SystemExit("incompatible execution approval contract")
import time
permit = approval.ExecutionApproval("bundle")
if permit.issue("probe", time.time() + 30) != 0 or permit.issue("duplicate", time.time() + 30) != 1:
    raise SystemExit("execution approval issuance failed")
nonce = permit.identity()
if not nonce or permit.remaining() <= 0 or permit.settle(nonce, "bundle", "probe", 2) != 2:
    raise SystemExit("execution approval settlement failed")
if not permit.retired() or permit.settle(nonce, "bundle", "probe", 1) != 0:
    raise SystemExit("execution approval replay accepted")
spec = importlib.util.spec_from_file_location("_pal_execution_process", sys.argv[6])
process = importlib.util.module_from_spec(spec)
spec.loader.exec_module(process)
if process.EXECUTION_PROCESS_VERSION != 1 or not process.LocalProcess("/").start(((), "", 1, None)):
    raise SystemExit("invalid local process contract")
spec = importlib.util.spec_from_file_location("_pal_sidecar", sys.argv[9])
sidecar = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sidecar)
if not callable(sidecar.unpack) or not callable(sidecar.respond):
    raise SystemExit("missing sidecar Portal codec")
spec = importlib.util.spec_from_file_location("_pal_plugin_manager", sys.argv[8])
manager = importlib.util.module_from_spec(spec)
spec.loader.exec_module(manager)
if manager.PLUGIN_MANAGER_VERSION != 1 or manager.PluginManager(1).start(("", (), ())) >= 0:
    raise SystemExit("invalid plugin Manager process contract")
spec = importlib.util.spec_from_file_location("_pal_checklist", sys.argv[7])
checklist = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checklist)
if checklist.CHECKLIST_CURSOR_VERSION != 1:
    raise SystemExit("incompatible Checklist cursor contract")
cursor = checklist.ResidentChecklist(1)
if cursor.replace((("item","pending"),))[0] or checklist.ResidentChecklist(1).show() != (0, 0, None):
    raise SystemExit("Checklist cursor crossed generations")
if cursor.mark("item")[0] or cursor.show() != (0, 0, None):
    raise SystemExit("Checklist cursor failed to retire")
spec = importlib.util.spec_from_file_location("_pal_execution_logical", sys.argv[5])
logical = importlib.util.module_from_spec(spec)
spec.loader.exec_module(logical)
if logical.EXECUTION_LOGICAL_VERSION != 4:
    raise SystemExit("incompatible execution logical contract")
store = logical.FileAuthority("scope")
evidence = ("result", "file", "digest", 1, ((1, 1, 0, 2, 2),), False, True, "read", "", (), ())
if store.begin("turn", 5) != (0, ("scope", "turn", 1, 5)) or store.grant("file", "digest", None) != (0, None):
    raise SystemExit("invalid initial file authority")
invalid_read = (1, b"/unused", "/unused", "another-scope", "1", None, None, (("1", "1"),), False, True)
if store.start_read(invalid_read) != (1, 0, -1) or store.poll_read(0, False) != (3, None):
    raise SystemExit("invalid file read scope or ticket isolation")
if (store.start_sources("batch", 0, (invalid_read, invalid_read)) != (1, 0, -1, False)
        or store.poll_sources(0, False) != 3
        or store.claim_read("batch", 0, invalid_read) != (3, 0, -1)):
    raise SystemExit("invalid ordered read window contract")
invalid_change = ("other", "/unused", b"/unused", 0, None, False, b"", (), False)
if (store.start_change(invalid_change) != (1, 0, -1) or store.poll_change(0, False) != (3, None, None)
        or store.claim_change(0, 0) != (3, None) or store.finish_change(0, 0, 0, False) != (3, None) or store.take_change_effect(0) != (3, None)):
    raise SystemExit("invalid mutation scope or receipt isolation")
if store.record(evidence)[0] or store.grant("file", "digest", None)[1][-1] != ("result",):
    raise SystemExit("invalid file delivery")
if store.grant("file", "digest", ()) != (0, None) or store.close() or store.record(evidence) != (6, None):
    raise SystemExit("invalid file authority visibility or retirement")
spec = importlib.util.spec_from_file_location("_pal_dreaming", sys.argv[4])
dreaming = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dreaming)
for _ in range(2):
    invoke = dreaming.open_image()
    try:
        invoke(30, "{}")
    except ValueError:
        pass
    else:
        raise SystemExit("Dreaming accepted an unbound candidate pin")
    try:
        invoke(31, "{}")
    except ValueError:
        pass
    else:
        raise SystemExit("Dreaming accepted an unbound catalogue request")
    frame = json.loads(invoke(32, json.dumps(dict(frame=None, roots=[], results=[], writes=[], after=[], preview=True))))
    if frame["nodes"] or frame["outcome"] != "no_changes" or frame["input_records"] != 0:
        raise SystemExit("invalid Dreaming review frontier")
    route = dict(id="local", levels=["low"], limit=100)
    profile = dict(session="", config=json.dumps(dict(request_timeout_seconds=10, output_tokens=200)),
                   models="{}", routes=dict(merge=route, review=route), prompts=["a", "b", "c", "d"], schemas=["{}", "{}"])
    heads = json.loads(invoke(33, json.dumps(profile)))["heads"]
    if len(heads) != 3 or heads[0]["policy"]["output"] != 100:
        raise SystemExit("invalid Dreaming request profile")
    usage = dict(calls=0, input_tokens=0, output_tokens=0, cost=0.0)
    result = json.loads(invoke(34, json.dumps(dict(usage=usage, delta=usage, finish="length"))))
    if result["outcome"] != "capacity" or result["usage"]["calls"] != 1:
        raise SystemExit("invalid Dreaming completion contract")
    if json.loads(invoke(35, json.dumps(dict(path="probe", rows=[])))) != []:
        raise SystemExit("invalid Dreaming cache disposition")
    plan = invoke(22, "")
    order = json.loads(plan(json.dumps(dict(ticket=0, event="start", limit=1, groups=[dict(kind="fact", cluster_id="c", refs=["a"])]))))
    if order["request"] != dict(kind="fact", review=False, submit=False, correction=""):
        raise SystemExit("invalid Dreaming measure order")
    submit = json.loads(plan(json.dumps(dict(ticket=order["ticket"], event="fits"))))
    cluster = dict(kind="fact", cluster_id="c", members=[dict(document_id="a", document_kind="fact", scope="global")])
    raw = json.dumps(dict(clusters=[dict(cluster_id="c", keep_refs=["a"], merges=[])]))
    ready = json.loads(plan(json.dumps(dict(ticket=submit["ticket"], event="generated", text=raw, clusters=[cluster]))))
    if ready["op"] != "commit" or ready["results"][0]["keep_refs"] != ["a"] or ready["record"] != {"no_changes": True}:
        raise SystemExit("invalid Dreaming native response disposition")
    plan(None)
    invoke(0, "")
"""
    subprocess.run([sys.executable, "-I", "-c", probe, prefix / "lib/pal-native/_pal_bunshin_guards.so",
                    prefix / "lib/pal-native/_pal_artifact_metadata.so",
                    prefix / "lib/pal-native/_pal_execution_approval.so",
                    prefix / "lib/pal-native/_pal_dreaming.so",
                    prefix / "lib/pal-native/_pal_execution_logical.so",
                    prefix / "lib/pal-native/_pal_execution_process.so",
                    prefix / "lib/pal-native/_pal_checklist.so",
                    prefix / "lib/pal-native/_pal_plugin_manager.so",
                    prefix / "lib/pal-native/_pal_sidecar.so"],
                   check=True, timeout=30)


def stage(build: Path, bundle: Path, wheel: Path, *, wheels: Path | None = None) -> None:
    config = {}
    for line in (build / "CMakeCache.txt").read_text().splitlines():
        if line.startswith(("PAL_NATIVE_", "CMAKE_BUILD_TYPE:", "CMAKE_HOME_DIRECTORY:")):
            key, _, value = line.partition("=")
            config[key.partition(":")[0]] = value
    source = Path(__file__).resolve().parents[1] / "src"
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
    tg = build / "telegram-provider-release"
    pins = [f"-D{key}={config[key]}" for key in
            ("PAL_NATIVE_JACQUARD_INCLUDE_DIR", "PAL_NATIVE_PORTAL_INCLUDE_DIR", "PAL_NATIVE_FF_INCLUDE_DIR", "PAL_NATIVE_LEASE_INCLUDE_DIR")]
    subprocess.run(["cmake", "-S", source.parent / "providers/telegram/native", "-B", tg,
                    "-DCMAKE_BUILD_TYPE=Release", "-DTG_LOOPBACK=OFF", *pins], check=True)
    subprocess.run(["cmake", "--build", tg], check=True)
    subprocess.run(["cmake", "--install", tg, "--prefix", prefix], check=True)
    if wheels is not None:
        stage_dependencies(wheels, bundle)
    manifest = inventory(prefix, wheel, dependencies=bundle / "dependencies")
    check_commands(prefix)
    (bundle / "native.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    shutil.copy2(__file__, bundle / "native_bundle.py")
    # A partial extraction must not silently become a wheel-only install.
    installer = bundle / "install-pal.sh"
    source_text = installer.read_text()
    if source_text.count("\nnative_bundle=0\n") != 1:
        raise ValueError("native release installer marker is missing or ambiguous")
    installer.write_text(source_text.replace("\nnative_bundle=0\n", "\nnative_bundle=1\n"))


def verify_install_receipts(destination: Path, pins: dict[str, str]) -> None:
    """Require pip's direct wheel receipts from the destination interpreter."""
    probe = """
from importlib.metadata import distributions
import json, sys
from pathlib import Path
for dist in distributions():
    receipt = dist.read_text("direct_url.json")
    if receipt and Path(dist.locate_file("")).resolve().is_relative_to(Path(sys.prefix).resolve()):
        archive = json.loads(receipt).get("archive_info", {})
        print(archive.get("hashes", {}).get("sha256", ""))
"""
    receipts = subprocess.check_output([destination / "bin/python", "-I", "-c", probe], text=True)
    missing = sorted(name for name, checksum in pins.items() if checksum not in receipts.splitlines())
    if missing:
        raise ValueError(f"missing installed native dependency receipts: {missing}")


def verify(bundle: Path, wheel: Path, destination: Path | None = None) -> None:
    prefix = bundle / "native"
    expected = json.loads((bundle / "native.json").read_text())
    if inventory(prefix, wheel, dependencies=bundle / "dependencies") != expected:
        raise ValueError("native bundle differs from wheel, platform, Python ABI or file inventory")
    check_commands(prefix)
    if destination is not None:
        if "dependencies" in expected:
            verify_install_receipts(destination, expected["dependencies"])
        shutil.copytree(prefix / "lib/pal-native", destination / "lib/pal-native", symlinks=True)
        shutil.copy2(prefix / "bin/pal-native", destination / "bin/pal-native")
        if (prefix / "channel").exists():
            shutil.copytree(prefix / "channel", destination / "channel")
        if inventory(destination, wheel, dependencies=bundle / "dependencies") != expected:
            raise ValueError("installed native files differ from release")
        check_commands(destination)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    parser.add_argument("wheel", type=Path)
    action = parser.add_mutually_exclusive_group()
    parser.add_argument("--dependency-wheels", type=Path)
    action.add_argument("--build", type=Path)
    action.add_argument("--install", type=Path)
    args = parser.parse_args()
    if args.dependency_wheels and not args.build:
        parser.error("--dependency-wheels requires --build")
    if args.build:
        stage(args.build, args.bundle, args.wheel, wheels=args.dependency_wheels)
    else:
        verify(args.bundle, args.wheel, args.install)


if __name__ == "__main__":
    main()
