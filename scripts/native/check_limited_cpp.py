"""Compile every Pal bundle unit even when an upstream library fails to build."""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shlex
import subprocess


# The SDK trusts a whole directory. Audit its contents as well as the
# compiler flags so that adding a sibling header cannot opt it out of LCPP.
TRUSTED_HEADERS = {
    "src/include/pal_native/interop/posix/open": {"file.hpp", "flags.hpp", "pidfd.hpp"},
    "src/include/pal_native/interop/posix/loader": {"credit.hpp"},
    "src/include/pal_native/interop/posix/process": {"child.hpp"},
    "src/include/pal_native/interop/uv/thread": {"start.hpp"},
    "src/include/pal_native/interop/uv/walk": {"handles.hpp"},
    "src/include/pal_native/interop/sqlite/config": {"options.hpp"},
    "src/include/pal_native/interop/ff/cancel": {"control.hpp"},
    "src/live/abi/cpython": {"descriptor.hpp"},
    "src/transport/abi/curl": {"handles.hpp"},
    "tests/isolated_demo/developer/abi/pipeline": {"pipeline_thread.hpp"},
    "tests/isolated_demo/developer/abi/sqlite": {"hooks.hpp"},
}


def check_trusted_headers(repo: Path, directories: set[Path]) -> None:
    for directory in sorted(directories):
        relative = directory.relative_to(repo)
        reviewed = TRUSTED_HEADERS.get(relative.as_posix())
        if not reviewed:
            raise ValueError(f"Unreviewed Limited C++ trusted directory: {directory}")
        entries = list(directory.iterdir())
        if ({entry.name for entry in entries} != reviewed
                or any(entry.is_symlink() or not entry.is_file() for entry in entries)):
            found = sorted(entry.name for entry in entries)
            raise ValueError(f"Trusted ABI contents changed under {relative}, expected regular files {sorted(reviewed)}, found {found}")


def check_policies(build: Path, compiler: str, lcpp: str, sdk: str) -> None:
    """Verify the plugin and SDK flags used by the actual production commands."""
    probe = Path(__file__).resolve().parent / "limited_cpp" / "contract.cpp"
    subprocess.run(
        [compiler, "-std=c++20", "-fsyntax-only", "-fno-exceptions", "-ferror-limit=0",
         lcpp, sdk, "-Xclang", "-add-plugin", "-Xclang", "lcpp",
         f"-fplugin-arg-lcpp-roots={probe.parent}", "-Xclang", "-verify",
         "-Xclang", "-verify-ignore-unexpected=note", str(probe)],
        cwd=build, check=True,
    )


def bundle_commands(build: Path, *extra_targets: str) -> list[list[str]]:
    commands = subprocess.check_output(
        ["ninja", "-t", "commands", "pal-native-bundle", *extra_targets], cwd=build, text=True
    )
    return [args for args in map(shlex.split, commands.splitlines()) if "-c" in args and "-o" in args]


def contract(build: Path, commands: list[list[str]]) -> Counter[tuple[str, str, tuple[str, ...]]]:
    """Compare a native bundle across separate Ninja builds and checkout roots."""
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    (home,) = (line.split("=", 1)[1] for line in cache if line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL="))
    root = Path(home).resolve()
    guards = ("-DPAL_NATIVE_REQUIRE_", "-DJSON_NOEXCEPTION", "-DPORTAL_NO_EXCEPTION_STRICT", "-DLSE_",
              "-fno-exceptions", "-fexceptions", "-UNDEBUG", "-DNDEBUG")
    inventory = Counter()
    for argv in commands:
        source = (build / argv[argv.index("-c") + 1]).resolve()
        if source.is_relative_to(root):
            output = Path(argv[argv.index("-o") + 1])
            target = next(part for part in output.parts if part.endswith(".dir"))
            inventory[(target, str(source.relative_to(root)), tuple(arg for arg in argv if arg.startswith(guards)))] += 1
    return inventory


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="Strict Clang build directory (Ninja)")
    parser.add_argument("--reference-build", type=Path, help="Compare sources, owners and compile guards with a normal Ninja bundle")
    parser.add_argument("--targets", nargs="+", default=[], help="Also audit these fixture targets and dependencies")
    parser.add_argument("-j", type=int, default=4)
    args = parser.parse_args()
    if args.j < 1:
        parser.error("-j must be positive")
    build = args.build.resolve()
    root = Path(__file__).resolve().parents[2] / "src"
    audit = build / "limited-audit"
    if args.reference_build:
        reference = args.reference_build.resolve()
        expected = contract(reference, bundle_commands(reference))
        actual = contract(build, bundle_commands(build))
        if not expected or expected != actual:
            parser.error(f"Bundle contract differs. Missing {expected - actual}, added {actual - expected}")
        print(f"Matched {actual.total()} Pal compile commands with {reference}", flush=True)
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    (sdk_root,) = (Path(line.split("=", 1)[1]) for line in cache if line.startswith("PAL_NATIVE_LIMITED_CPP_DIR:"))
    warning_file = sdk_root / "cmake/warnings.rsp"
    warnings = set(shlex.split(warning_file.read_text(), comments=True))
    minimum = {"-Werror", "-Wreturn-stack-address", "-Wunsequenced", "-Wdangling-gsl", "-Wconversion",
               "-Wuninitialized", "-Wsometimes-uninitialized", "-Wunused-result", "-Wimplicit-fallthrough",
               "-Wvla", "-Wparentheses", "-Wreturn-type", "-Wcast-qual"}
    if not minimum <= warnings:
        parser.error(f"Incomplete Limited C++ warning policy in {warning_file}: {sorted(minimum - warnings)}")
    jobs = []
    stamps = set()
    policies = set()
    trusted: set[Path] = set()
    for argv in bundle_commands(build, *args.targets):
        source = (build / argv[argv.index("-c") + 1]).resolve()
        if not (source.is_relative_to(root) or source.is_relative_to(root.parent / "tests")):
            continue
        required = {
            f"-fplugin-arg-lcpp-roots={root.parent / 'tests'}",
            "-DPAL_LIMITED_CPP=1", "-fno-exceptions", f"-fplugin-arg-lcpp-roots={root}",
            *warnings,
        }
        loaded = [argv[i + 3] for i in range(len(argv) - 3)
                  if argv[i:i + 3] == ["-Xclang", "-add-plugin", "-Xclang"]]
        if missing_flags := required.difference(argv):
            parser.error(f"{source} is missing strict flags {sorted(missing_flags)}. Check PAL_NATIVE_LIMITED_CPP_ALL")
        if loaded.count("lcpp") != 1 or "-fexceptions" in argv:
            parser.error(f"{source} must enable the lcpp action once with exceptions disabled")
        modules = [flag for flag in argv if flag.startswith("-fplugin=")]
        sdk = [flag for flag in argv if flag.startswith("-fplugin-arg-lcpp-sdk=")]
        if len(modules) != 1 or Path(modules[0].split("=", 1)[1]).stem != "lcpp" or len(sdk) != 1:
            parser.error(f"{source} must load one Limited C++ plugin and SDK")
        policies.add((argv[0], modules[0], sdk[0]))
        for flag in argv:
            if flag.startswith("-fplugin-arg-lcpp-trusted="):
                trusted.add((build / flag.split("=", 1)[1]).resolve())
            if flag.startswith("-include") and flag.endswith("-lcpp.h"):
                stamps.add(str(Path(flag.removeprefix("-include")).relative_to(build)))
        # Never overwrite a real object or dependency file managed by Ninja.
        output = (build / argv[argv.index("-o") + 1]).resolve()
        obj = audit / output.relative_to(build)
        for flag in ("-o", "-MF", "-MT"):
            if flag in argv:
                argv[argv.index(flag) + 1] = str(obj) + (".d" if flag == "-MF" else "")
        jobs.append((obj, argv + ["-ferror-limit=0", "-fno-caret-diagnostics"]))
    if not jobs or not stamps:
        parser.error("No checked Pal sources found. Use a native bundle build")
    try:
        check_trusted_headers(root.parent, trusted)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    targets = subprocess.check_output(["ninja", "-t", "targets", "all"], cwd=build, text=True)
    generated = [
        line.split(":")[0]
        for line in targets.splitlines()
        if line.startswith("generated/") and line.endswith(": CUSTOM_COMMAND")
    ]
    # CMake attaches order-only link dependencies even to stamp files. Run
    # the build's own standalone generators without those unrelated edges.
    subprocess.run(["ninja", "-j", str(args.j), "lcpp_plugin"], cwd=build, check=True)
    for flags in sorted(policies):
        check_policies(build, *flags)
    # Existing SDK stamps are empty force-includes. Touching them during
    # an audit invalidates every real object even when no input changed.
    missing = sorted(stamp for stamp in stamps if not (build / stamp).is_file())
    generators = subprocess.check_output(
        ["ninja", "-t", "commands", "-s", *missing, *generated], cwd=build, text=True
    ) if missing or generated else ""
    for line in generators.splitlines():
        argv = shlex.split(line)
        if argv[:3] != ["cd", str(build), "&&"] or "&&" in argv[3:]:
            parser.error(f"Unexpected generator command: {line}")
        subprocess.run(argv[3:], cwd=build, check=True)

    def compile_unit(job: tuple[Path, list[str]]) -> int:
        obj, argv = job
        obj.parent.mkdir(parents=True, exist_ok=True)
        obj.unlink(missing_ok=True)
        log = obj.with_suffix(".log")
        with log.open("w") as stream:
            result = subprocess.run(argv, cwd=build, stdout=stream, stderr=subprocess.STDOUT)
        if result.returncode:
            print(f"Failed {log.relative_to(build)}", flush=True)
        return result.returncode

    with ThreadPoolExecutor(args.j) as pool:
        passed = list(pool.map(compile_unit, jobs)).count(0)
    print(f"{passed}/{len(jobs)} Pal translation units passed. Logs in {audit}")
    return int(passed != len(jobs))


if __name__ == "__main__":
    raise SystemExit(main())
