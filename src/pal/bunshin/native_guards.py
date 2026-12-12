"""Load the Manager's Portal guard image from the CLI installation."""
from __future__ import annotations

from functools import cache
from importlib.util import module_from_spec, spec_from_file_location
from types import ModuleType

from pal.native_launch import installed_executable


@cache
def load_role_guards() -> ModuleType:
    # The sidecar and the CLI share a prefix. Never search a role root,
    # PYTHONPATH, or the transitional resident extension for these owners.
    prefix = installed_executable().parent.parent
    image = prefix / "lib" / "pal-native" / "_pal_bunshin_guards.so"
    if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
        raise ImportError(f"Invalid or missing installed Bunshin guard image: {image}")
    spec = spec_from_file_location("_pal_bunshin_guards", image)
    if spec is None or spec.loader is None:
        raise ImportError(f"Unable to load installed Bunshin guard image: {image}")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module
