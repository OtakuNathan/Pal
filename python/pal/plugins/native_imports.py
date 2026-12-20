"""Load fresh plugin sources without changing shared DTOs."""
from __future__ import annotations

from collections.abc import Iterator, Sequence
from contextlib import contextmanager
from importlib import import_module, invalidate_caches, util
from importlib.machinery import ModuleSpec, PathFinder, SourceFileLoader
import sys
from pathlib import Path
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
        self.thread: int | None = get_ident()

    def owns(self, name: str) -> bool:
        return any(name == prefix or name.startswith(prefix + ".") for prefix in self.prefixes)

    def find_spec(self, fullname: str, path: Sequence[str] | None = None,
                  target: ModuleType | None = None) -> ModuleSpec | None:
        if (self.thread is not None and get_ident() != self.thread) or not self.owns(fullname):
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


class _ExecutionImports(_RegistrationImports):
    """Resolve the fixed extension namespaces only in the admitted package."""

    def __init__(self, prefixes: tuple[str, ...], directory: Path):
        super().__init__(prefixes)
        if directory.resolve(strict=True) != directory:
            raise ImportError("invalid extension package path")
        self.directory = directory

    def find_spec(self, fullname: str, path: Sequence[str] | None = None,
                  target: ModuleType | None = None) -> ModuleSpec | None:
        if self.thread != get_ident() or not self.owns(fullname):
            return None
        spec = super().find_spec(fullname, path if path is not None else [str(self.directory)], target)
        if spec is None or not spec.origin or not isinstance(spec.loader, _FreshSource):
            raise ImportError("missing execution extension source")
        origin = Path(spec.origin)
        if origin.resolve(strict=True) != origin or not origin.is_relative_to(self.directory):
            raise ImportError("execution extension source outside package")
        return spec


@contextmanager
def registration_imports(entry: str, prefixes: tuple[str, ...], *, directory: Path | None = None) -> Iterator[None]:
    """Resident serializes registration after retirement of the last reader."""
    if not prefixes:
        yield
        return
    package, _, child = entry.rpartition(".")
    extension = entry == "pal_shell_native.native_tools" and prefixes == ("pal_shell_native", "pal_shell_remote", "pal_shell_contracts")
    if extension != (directory is not None):
        raise ValueError("execution extension requires its installed package directory")
    if child != "native_tools" or (not extension and not package.startswith("pal.plugins_builtin.")) or prefixes[0] != package:
        raise ValueError("invalid tool facade import scope")
    invalidate_caches()
    scope = _ExecutionImports(prefixes, directory) if directory else _RegistrationImports(prefixes)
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


class ChannelPackageImports(_RegistrationImports):
    """Fresh source for one private namespace, including provider lane imports."""

    def __init__(self, package: str) -> None:
        if not package.startswith("_pal_native_channel_package_") or not package.isidentifier():
            raise ValueError("invalid channel facade import scope")
        super().__init__((package,))
        self.thread = None
        if any(self.owns(name) for name in tuple(sys.modules)):
            raise RuntimeError("channel package namespace already owned")
        invalidate_caches()
        sys.meta_path.insert(sys.meta_path.index(PathFinder), self)

    def load_contribution(self, source: str) -> ModuleType:
        name = self.prefixes[0] + ".native_physical"
        spec = util.spec_from_file_location(name, source, loader=_FreshSource(name, source))
        if spec is None or spec.loader is None:
            raise ImportError("physical package contribution cannot be loaded")
        module = util.module_from_spec(spec)
        sys.modules[name] = module
        spec.loader.exec_module(module)
        return module

    def release(self) -> None:
        sys.meta_path.remove(self)
        self.evict()


@contextmanager
def observer_imports(directory: Path, entrypoint: str) -> Iterator[ModuleType]:
    """Confine legacy bare sibling imports to the registration thread."""
    siblings = tuple(path.stem for path in directory.glob("*.py")
                     if path.stem.isidentifier() and not path.stem.startswith("__"))
    if entrypoint not in siblings or any(name in sys.modules for name in siblings):
        raise ImportError("missing or conflicting observer entrypoint or sibling")

    class LocalSources(_RegistrationImports):
        def find_spec(self, fullname, path=None, target=None):
            if path is None:
                path = [str(directory)]
            return super().find_spec(fullname, path, target)

    scope = LocalSources(siblings)
    invalidate_caches()
    sys.meta_path.insert(sys.meta_path.index(PathFinder), scope)
    try:
        module = import_module(entrypoint)
        if module.__file__ != str(directory / (entrypoint + ".py")):
            raise ImportError("observer entrypoint outside its bundle")
        yield module
    finally:
        sys.meta_path.remove(scope)
        for name in siblings:
            loaded = sys.modules.get(name)
            if loaded is not None and vars(loaded).get("__file__") == str(directory / (name + ".py")):
                sys.modules.pop(name, None)
