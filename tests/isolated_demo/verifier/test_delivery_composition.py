"""Verifier-owned composition check for the delivered ``pal-native-demo`` target.

The standalone demo has explicit sources separate from the resident,
transport, provider modules and test drivers. Verify the CLI and library
do not overlap, that the demo owns its complete implementation and
that the other native sources have a build declaration.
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


def _target_sources(target: str) -> set[Path]:
    text = CMAKE_LISTS.read_text(encoding="utf-8")
    match = re.search(rf"add_(?:executable|library)\(\s*{re.escape(target)}\s+(.*?)\)", text, re.S)
    assert match, f"the CMake project no longer declares the target {target}"
    body = match.group(1)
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
    demo_dirs = {"demo", "corpus", "edge", "evidence", "reference"}
    expected = {path.resolve() for folder in demo_dirs for path in (PROJECT_DIR / folder).rglob("*.cpp")}
    assert composed == expected


def test_every_native_translation_unit_has_a_build_declaration() -> None:
    text = re.sub(r"#.*", "", CMAKE_LISTS.read_text(encoding="utf-8"))
    ir = re.search(r"set\(PAL_NATIVE_IR_SOURCES\s+([^)]+)\)", text)
    assert ir
    sources = set()
    for body in re.findall(r"(?:add_library|add_executable|target_sources|python3_add_library)\(([^)]+)\)", text, re.I):
        for token in body.replace("${PAL_NATIVE_IR_SOURCES}", ir[1]).split():
            if token.endswith(".cpp"):
                sources.add((PROJECT_DIR / token).resolve())
    shapes = (PROJECT_DIR / "cmake/NativeShapes.cmake").read_text(encoding="utf-8")
    loop = re.search(r"foreach\(shape IN ITEMS ([^)]+)\)\s+add_library\(pal_model_\$\{shape\} MODULE "
                     r"\$\{native_root\}/model/shapes/\$\{shape\}\.cpp\)", shapes)
    assert loop
    sources.update(PROJECT_DIR / "model/shapes" / f"{name}.cpp" for name in loop[1].split())
    orphaned = sorted(str(p.relative_to(PROJECT_DIR)) for p in PROJECT_DIR.rglob("*.cpp") if p.resolve() not in sources)
    assert not orphaned, f"Native implementation files with no target declaration: {orphaned}"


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
