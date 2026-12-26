"""Compile every Pal bundle unit even when an upstream library fails to build."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shlex
import subprocess


def check_exchange_policy(build: Path, audit: Path, compiler: str, plugin: str) -> None:
    """Check the Pal-only policy with the module just built by Ninja."""
    audit.mkdir(parents=True, exist_ok=True)
    probe = audit / "exchange_policy.cpp"
    prefix = """#include <utility>
struct Value { int x; };
struct Other { void exchange(int) {} };
"""
    for bad, sample in (
        (False, """Value take(Value& value) {return std::exchange(value, {});}
void other() {Other{}.exchange(1);}
void callback(void (*&fn)()) {std::exchange(fn, nullptr)();}
"""),
        (True, """void bad(Value& v) { std::exchange(v, {}); }
void branch(Value& v) { if (v.x) (void)std::exchange(v, {}); }
template<class T> void in_template(T& v) { std::exchange(v, T{}); }
"""),
    ):
        probe.write_text(prefix + sample)
        result = subprocess.run(
            [compiler, "-std=c++20", "-fsyntax-only", plugin, "-Xclang", "-add-plugin",
             "-Xclang", "pal_exchange", f"-fplugin-arg-pal_exchange-root={audit}", str(probe)],
            cwd=build, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        if (bad and (result.returncode != 1 or result.stdout.count("[PAL001]") != 3)) or (
            not bad and result.returncode
        ):
            raise RuntimeError(f"Unexpected Pal exchange diagnostics for {sample}\n{result.stdout}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="Strict Clang build directory (Ninja)")
    parser.add_argument("-j", type=int, default=4)
    args = parser.parse_args()
    if args.j < 1:
        parser.error("-j must be positive")
    build = args.build.resolve()
    root = Path(__file__).resolve().parents[2] / "src"
    audit = build / "limited-audit"
    commands = subprocess.check_output(
        ["ninja", "-t", "commands", "pal-native-bundle"], cwd=build, text=True
    )
    jobs = []
    stamps = set()
    policies = set()
    for line in commands.splitlines():
        argv = shlex.split(line)
        if "-c" not in argv or "-o" not in argv:
            continue
        source = (build / argv[argv.index("-c") + 1]).resolve()
        if not source.is_relative_to(root):
            continue
        required = {
            "pal_exchange", f"-fplugin-arg-pal_exchange-root={root}",
            "lcpp", "-add-plugin", f"-fplugin-arg-lcpp-roots={root}",
            "-Werror=return-stack-address", "-Werror=unsequenced",
            "-Werror=dangling-gsl", "-Werror=conversion",
        }
        if not required.issubset(argv) or not any(flag.startswith("-fplugin=") for flag in argv):
            parser.error(f"{source} is missing strict checks. Enable PAL_NATIVE_LIMITED_CPP_ALL")
        modules = [flag for flag in argv if flag.startswith("-fplugin=")]
        policy = [flag for flag in modules if "pal_exchange_check" in Path(flag.split("=", 1)[1]).name]
        if len(policy) != 1 or len(modules) < 2:
            parser.error(f"{source} must load both Limited C++ and the Pal exchange check")
        policies.add((argv[0], policy[0]))
        for flag in argv:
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
    targets = subprocess.check_output(["ninja", "-t", "targets", "all"], cwd=build, text=True)
    generated = [
        line.split(":")[0]
        for line in targets.splitlines()
        if line.startswith("generated/") and line.endswith(": CUSTOM_COMMAND")
    ]
    # CMake attaches order-only link dependencies even to stamp files. Run
    # the build's own standalone generators without those unrelated edges.
    subprocess.run(["ninja", "-j", str(args.j), "lcpp_plugin", "pal_exchange_stamp"], cwd=build, check=True)
    for compiler, plugin in sorted(policies):
        check_exchange_policy(build, audit, compiler, plugin)
    generators = subprocess.check_output(
        ["ninja", "-t", "commands", "-s", *sorted(stamps), *generated], cwd=build, text=True
    )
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
