"""Check Pal declarations, definitions and lambdas for an eleventh parameter."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import sys

if __package__:
    from .check_limited_cpp import bundle_commands
else:
    from check_limited_cpp import bundle_commands


def matcher(root: Path) -> str:
    # The matcher indexes parameters from zero. Inspect authored signatures once,
    # independent of the number of specializations a parameter pack produces.
    pattern = re.escape(root.as_posix()) + "/(src|tests)/"
    return (
        "match functionDecl(hasParameter(10, parmVarDecl()), unless(isImplicit()), "
        f'unless(isTemplateInstantiation()), isExpansionInFileMatching("^{pattern}"))'
    )


def query_arguments(command: list[str]) -> list[str]:
    # Clang Tooling builds an AST without running compiler plugins. Preserve
    # includes, defines and dialect. The separate Limited C++ build runs every
    # original flag and is still required.
    args = command[1:min(command.index(flag) for flag in ("-MD", "-o", "-c") if flag in command)]
    for i in range(len(args)):
        if args[i:i + 4] == ["-Xclang", "-add-plugin", "-Xclang", "lcpp"]:
            del args[i:i + 4]
            break
    flags = [arg for arg in args if not arg.startswith(("-fplugin-arg-lcpp-", "-fplugin="))]
    return [*flags, "-fno-caret-diagnostics", "-fno-color-diagnostics"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="Previously built Pal Ninja tree")
    parser.add_argument("--targets", nargs="+", default=[], help="Additional fixture targets")
    parser.add_argument("--clang-query", default="clang-query-19")
    parser.add_argument("-j", type=int, default=4)
    options = parser.parse_args()
    if options.j < 1:
        parser.error("-j must be positive")
    build = options.build.resolve()
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    (home,) = (line.split("=", 1)[1] for line in cache if line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL="))
    root = Path(home).resolve().parent
    query = matcher(root)
    jobs = []
    for command in bundle_commands(build, *options.targets):
        source = (build / command[command.index("-c") + 1]).resolve()
        if source.is_relative_to(root / "src") or source.is_relative_to(root / "tests"):
            jobs.append([options.clang_query, "-c", query, str(source), "--", *query_arguments(command)])
    if not jobs:
        parser.error("No Pal translation units found")

    def check(argv: list[str]) -> bool:
        result = subprocess.run(argv, cwd=build, text=True, capture_output=True)
        # Some parse failures return zero and print '0 matches.' alongside a
        # compiler error. Keep ordinary build warnings visible and fail on any
        # other diagnostic. The strict build also treats warnings as errors.
        if result.stderr:
            print(result.stderr, end="", file=sys.stderr)
        diagnostics = result.stderr.splitlines()
        clean = all(
            line.startswith("In file included from ") or ": warning: " in line or ": note: " in line
            for line in diagnostics
        )
        if result.returncode or not clean or result.stdout.strip() != "0 matches.":
            print(f"{argv[3]}\n{result.stdout}", file=sys.stderr, flush=True)
            return False
        return True

    with ThreadPoolExecutor(options.j) as pool:
        passed = sum(pool.map(check, jobs))
    print(f"{passed}/{len(jobs)} Pal compile commands passed the ten-parameter check")
    return int(passed != len(jobs))


if __name__ == "__main__":
    raise SystemExit(main())
