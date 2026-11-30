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
import sys
from pathlib import Path
from types import ModuleType

_EXPERIMENT_ROOT = Path(__file__).resolve().parent.parent


class ReferenceDependencyError(RuntimeError):
    """A required public dependency module is unavailable."""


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
