"""Refresh drained first-party tool modules without changing shared DTOs."""
from __future__ import annotations

from collections.abc import Iterator, Sequence
from contextlib import contextmanager
from importlib import invalidate_caches
from importlib.machinery import ModuleSpec, PathFinder, SourceFileLoader
import sys
from threading import get_ident
from types import CodeType, ModuleType


class _FreshSource(SourceFileLoader):
    def get_code(self, fullname: str) -> CodeType:
        # Timestamp-based bytecode can match a different edit of the same size.
        source = self.get_filename(fullname)
        return self.source_to_code(self.get_data(source), source)


class _RegistrationImports:
    def __init__(self, prefixes: tuple[str, ...]) -> None:
        self.prefixes = prefixes
        self.thread = get_ident()

    def owns(self, name: str) -> bool:
        return any(name == prefix or name.startswith(prefix + ".") for prefix in self.prefixes)

    def find_spec(self, fullname: str, path: Sequence[str] | None = None,
                  target: ModuleType | None = None) -> ModuleSpec | None:
        if get_ident() != self.thread or not self.owns(fullname):
            return None
        spec = PathFinder.find_spec(fullname, path, target)
        if spec and isinstance(spec.loader, SourceFileLoader):
            spec.loader = _FreshSource(fullname, spec.loader.get_filename(fullname))
        return spec

    def evict(self) -> None:
        for name in tuple(sys.modules):
            if self.owns(name):
                removed = sys.modules.pop(name, None)
                parent, _, attr = name.rpartition(".")
                owner = sys.modules.get(parent)
                if owner is not None and removed is not None and vars(owner).get(attr) is removed:
                    del vars(owner)[attr]


@contextmanager
def registration_imports(entry: str, prefixes: tuple[str, ...]) -> Iterator[None]:
    """Resident serializes registration after retirement of the last reader."""
    if not prefixes:
        yield
        return
    package, _, child = entry.rpartition(".")
    if child != "native_tools" or not package.startswith("pal.plugins_builtin.") or prefixes[0] != package:
        raise ValueError("invalid tool facade import scope")
    invalidate_caches()
    scope = _RegistrationImports(prefixes)
    position = sys.meta_path.index(PathFinder)
    scope.evict()
    sys.meta_path.insert(position, scope)
    try:
        yield
    except BaseException:
        scope.evict()
        raise
    finally:
        sys.meta_path.remove(scope)
