"""Locate the public dependency modules without copying their contracts.

``python_boundary_corpus`` and ``python_boundary_evidence`` each own their
implementation and publish only the ``.pyi`` contract this module imports. The
isolated CMake/CTest project links the three pinned projects, so an installed
module is preferred; otherwise the sibling module directory under
``experiments/native_core`` is resolved by the declared module name. No format
or contract is reimplemented here.
"""
from __future__ import annotations

import importlib
import importlib.util
import subprocess
import sys
from pathlib import Path
from types import ModuleType

_EXPERIMENT_ROOT = Path(__file__).resolve().parent.parent


# Importing a local fixture must not select a checkout from ambient env.
# Only the reference entry point authenticates a source before assembly.
_verified_revision: str | None = None


def verified_legacy_revision() -> str | None:
    return _verified_revision


class ReferenceDependencyError(RuntimeError):
    """A required public dependency module is unavailable."""


def select_legacy_source(root: Path) -> str:
    """Load only an explicitly selected, clean reference checkout in the child."""
    global _verified_revision
    source = root.resolve() / "src"
    if not (source / "pal/runtime_app.py").is_file():
        raise ReferenceDependencyError("legacy reference checkout is missing runtime_app")
    git = ["git", "-C", str(source.parent)]
    try:
        toplevel = subprocess.check_output([*git, "rev-parse", "--show-toplevel"], text=True).strip()
        if Path(toplevel).resolve() != source.parent:
            raise ReferenceDependencyError("legacy reference requires the checkout root")
        revision = subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip()
        dirty = subprocess.check_output(
            [*git, "status", "--porcelain", "--untracked-files=all", "--", "src"], text=True
        )
    except (OSError, subprocess.CalledProcessError) as error:
        raise ReferenceDependencyError("cannot verify legacy reference checkout") from error
    if revision not in {
        "8ad7788cc32a2d95431adbfe3dedd9a1ac89ac00",
        "278746586f47da59a16db6e36b60e8378a3792bf",
    } or dirty:
        raise ReferenceDependencyError("legacy reference requires an unmodified pinned source tree")
    sys.path.insert(0, str(source))
    try:
        import pal
    finally:
        sys.path.remove(str(source))

    if Path(pal.__file__).resolve().parent != source / "pal":
        raise ReferenceDependencyError("legacy reference loaded from another checkout")
    _verified_revision = revision
    return revision


def _candidate_paths(module_name: str) -> list[Path]:
    candidates = [Path(__file__).resolve().parent / f"{module_name}.py"]
    for directory in sorted(_EXPERIMENT_ROOT.iterdir()):
        if directory.is_dir() and not directory.name.startswith((".", "_")):
            candidates.append(directory / f"{module_name}.py")
    return candidates


def load_dependency(module_name: str) -> ModuleType:
    """Import one declared public dependency module or raise a diagnostic."""
    try:
        return importlib.import_module(module_name)
    except ModuleNotFoundError as error:
        if error.name != module_name:
            raise ReferenceDependencyError(
                f"{module_name} import failed: {error}"
            ) from error
    for path in _candidate_paths(module_name):
        if not path.is_file():
            continue
        spec = importlib.util.spec_from_file_location(module_name, path)
        if spec is None or spec.loader is None:
            continue
        module = importlib.util.module_from_spec(spec)
        sys.modules[module_name] = module
        # The frozen modules can import private siblings (e.g. _evidence_format).
        # Give only the selected implementation's directory priority while loading.
        parent = str(path.parent)
        sys.path.insert(0, parent)
        try:
            spec.loader.exec_module(module)
        except BaseException:
            sys.modules.pop(module_name, None)
            raise
        finally:
            sys.path.remove(parent)
        return module
    raise ReferenceDependencyError(
        f"missing public dependency module {module_name!r}"
    )
