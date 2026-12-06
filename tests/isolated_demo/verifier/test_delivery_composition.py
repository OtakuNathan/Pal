"""Verifier-owned composition check for the delivered ``pal-native-demo`` target.

The module's only consumer surface is the standalone executable, whose CLI
(``demo/main.cpp``) calls ``run_demo`` and ``run_incarnation``. This module owns the
CMake composition (``experiments/native_core/CMakeLists.txt``), so every translation
unit of its implementation must be composed into the executable or into the
``pal_native_demo_core`` library. A translation unit that is composed into neither
cannot be linked: the CLI's own entrypoint would be missing from the delivered binary.

The checks derive the target source lists from the real ``CMakeLists.txt`` (glob,
filter and explicit sources), so a composition that drops a module TU fails here.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[3]
PROJECT_DIR = REPO_ROOT / "experiments" / "native_core"
CMAKE_LISTS = PROJECT_DIR / "CMakeLists.txt"


def _build_dir() -> Path:
    root = os.environ.get("PAL_VERIFIER_BUILD_DIR")
    path = Path(root) / "composition" if root else Path(tempfile.mkdtemp(prefix="pal-compose-"))
    path.mkdir(parents=True, exist_ok=True)
    return path


def _variable_substitutions(text: str) -> dict[str, str]:
    match = re.search(
        r"file\(GLOB_RECURSE\s+(?P<var>\w+)(?:\s+CONFIGURE_DEPENDS)?\s+(?P<root>[^\s)]+)/\*\.cpp",
        text,
    )
    assert match, "the experiment CMakeLists no longer declares a recursive source glob"
    root = Path(match.group("root").replace("${CMAKE_CURRENT_SOURCE_DIR}", str(PROJECT_DIR)))
    sources = {str(path) for path in root.rglob("*.cpp")}
    filtered = re.search(
        rf"list\(FILTER\s+{re.escape(match.group('var'))}\s+(EXCLUDE|INCLUDE)\s+REGEX\s+\"([^\"]+)\"",
        text,
    )
    if filtered:
        # The filter is a CMake quoted argument: a doubled backslash in the source is one
        # literal backslash in the regex CMake uses.
        pattern = re.compile(filtered.group(2).replace("\\\\", "\\"))
        if filtered.group(1) == "EXCLUDE":
            sources = {path for path in sources if not pattern.search(path)}
        else:
            sources = {path for path in sources if pattern.search(path)}
    return {f"${{{match.group('var')}}}": "\n".join(sorted(sources))}


def _target_sources(target: str) -> set[Path]:
    text = CMAKE_LISTS.read_text(encoding="utf-8")
    match = re.search(rf"add_(?:executable|library)\(\s*{re.escape(target)}\s+(.*?)\)", text, re.S)
    assert match, f"the CMake project no longer declares the target {target}"
    body = match.group(1)
    for variable, expansion in _variable_substitutions(text).items():
        body = body.replace(variable, " " + expansion)
    sources: set[Path] = set()
    for token in body.split():
        if token.endswith(".cpp"):
            sources.add((PROJECT_DIR / token).resolve())
    return sources


def _composed_sources() -> set[Path]:
    return _target_sources("pal-native-demo") | _target_sources("pal_native_demo_core")


def test_no_translation_unit_is_compiled_into_both_targets() -> None:
    """A unit offered by both the library and the executable breaks the link."""
    shared = sorted(
        path.relative_to(PROJECT_DIR).as_posix()
        for path in _target_sources("pal-native-demo") & _target_sources("pal_native_demo_core")
    )
    assert not shared, (
        "these module translation units are composed into both the library and the "
        f"executable, so their symbols are defined twice: {shared}"
    )


def test_every_module_translation_unit_is_composed_into_a_target() -> None:
    composed = _composed_sources()
    orphaned = sorted(
        path.relative_to(PROJECT_DIR).as_posix()
        for path in (path.resolve() for path in PROJECT_DIR.rglob("*.cpp"))
        if path not in composed
    )
    assert not orphaned, (
        "these module translation units are compiled into no target, so the executable "
        f"cannot link its own entrypoint: {orphaned}"
    )


def test_the_cli_link_dependencies_are_defined_in_composed_sources() -> None:
    """Every contract symbol ``main.cpp`` references must be defined by a composed TU.

    The composed translation units under ``demo/`` build without the pinned externals,
    so their objects are real providers here: a symbol the CLI needs is satisfiable
    only if one of those objects defines it.
    """
    compiler = shutil.which("g++") or shutil.which("c++")
    if compiler is None:
        pytest.skip("no C++ compiler is installed, so link dependencies cannot be inspected")
    if shutil.which("nm") is None:
        pytest.skip("nm is not installed, so link dependencies cannot be inspected")
    build = _build_dir()
    main_source = PROJECT_DIR / "demo" / "main.cpp"
    cli_object = build / "main.o"
    _compile(compiler, main_source, cli_object)

    providers: set[str] = set()
    for source in sorted(_composed_sources()):
        if source.suffix != ".cpp" or source == main_source.resolve():
            continue
        object_path = build / (source.stem + ".o")
        try:
            _compile(compiler, source, object_path)
        except AssertionError:
            # A sibling module implementation may need the pinned externals; it is not a
            # provider for the CLI's own demo symbols either way.
            continue
        _, defined = _object_contract_symbols(object_path)
        providers.update(defined)

    undefined, _ = _object_contract_symbols(cli_object)
    checked = len(undefined)
    missing = sorted(undefined - providers)
    assert checked > 0, (
        "the compiled CLI object references no contract symbol, so this check was "
        "invalidated rather than satisfied"
    )
    assert not missing, (
        "no composed translation unit defines symbols the CLI calls, so the delivered "
        f"executable cannot link: {missing}"
    )


def _contract_symbols(output: str) -> tuple[set[str], set[str]]:
    """Read full demangled signatures from POSIX nm output on ELF and Mach-O."""
    undefined: set[str] = set()
    defined: set[str] = set()
    for line in output.splitlines():
        # GNU nm omits the value/size for undefined symbols; Darwin llvm-nm
        # supplies zeroes. Unlike the default format, -P puts the type after
        # the symbol on both platforms. Signatures themselves can contain spaces.
        match = re.fullmatch(
            r"(pal::native_v1::.+?)\s+([A-Za-z])(?:\s+[0-9a-fA-F]+){0,2}\s*", line
        )
        if match is None:
            continue
        symbol, kind = match.groups()
        if kind == "U":
            undefined.add(symbol)
        elif kind.isupper():
            defined.add(symbol)
    return undefined, defined


def _object_contract_symbols(object_path: Path) -> tuple[set[str], set[str]]:
    result = subprocess.run(
        ["nm", "-P", "-C", str(object_path)], capture_output=True, text=True, timeout=120
    )
    assert result.returncode == 0, result.stdout + result.stderr
    return _contract_symbols(result.stdout)


@pytest.mark.parametrize("undefined_record", [
    "pal::native_v1::run_demo(int, char const*) U         ",
    "pal::native_v1::run_demo(int, char const*) U 0 0",
])
def test_posix_nm_contract_symbols_preserve_exact_signatures(undefined_record: str) -> None:
    output = "\n".join((
        undefined_record,
        "pal::native_v1::run_demo(int) T a 10",
        "pal::native_v1::local_helper() t 10 4",
        "main T 20 10",
    ))
    undefined, defined = _contract_symbols(output)
    assert undefined == {"pal::native_v1::run_demo(int, char const*)"}
    assert defined == {"pal::native_v1::run_demo(int)"}
    assert undefined - defined == undefined


def _compile(compiler: str, source: Path, object_path: Path) -> None:
    compiled = subprocess.run(
        [
            compiler,
            "-std=c++20",
            f"-I{PROJECT_DIR / 'include'}",
            f"-I{PROJECT_DIR / 'demo'}",
            "-c",
            str(source),
            "-o",
            str(object_path),
        ],
        capture_output=True,
        text=True,
        timeout=300,
    )
    assert compiled.returncode == 0, compiled.stdout + compiled.stderr
