"""Select the resident implementation before opening runtime state."""
from __future__ import annotations

from dataclasses import dataclass
from importlib import import_module
from importlib.util import find_spec
from types import ModuleType


NATIVE_CONTRACT_VERSION = 2
NATIVE_MODULE = "_pal_native_resident"


class NativeDrainError(RuntimeError):
    """The resident has joined with an unresolved effect recorded in its drain."""


def load_native_extension() -> ModuleType:
    module = import_module(NATIVE_MODULE)
    try:
        version = module.CONTRACT_VERSION
    except AttributeError as exc:
        raise ImportError("native resident extension does not declare its contract version") from exc
    if version != NATIVE_CONTRACT_VERSION:
        raise ImportError(f"native resident contract {version!r}; expected {NATIVE_CONTRACT_VERSION}")
    return module


@dataclass(frozen=True)
class NativeFeatures:
    http: bool
    websocket: bool


def load_native_features() -> NativeFeatures:
    """The optional feature declaration belongs to the native ABI boundary.

    ABI-v2 wheels predating an optional service may omit its flag. That
    explicitly means the service is unavailable, not an implicit fallback.
    """
    module = load_native_extension()
    try:
        http = module.HTTP_ENABLED
    except AttributeError:
        http = 0
    try:
        websocket = module.WS_ENABLED
    except AttributeError:
        websocket = 0
    return NativeFeatures(http == 1, websocket == 1)


def select_native_module(requested: bool | None) -> ModuleType | None:
    """Native wheel defaults to native; portable wheels retain Python.

    An installed but invalid extension is an error, not silent rollback.
    Explicit Python mode does not attempt to load the native module.
    """
    if requested is False or (requested is None and find_spec(NATIVE_MODULE) is None):
        return None
    return load_native_extension()


def select_native_core(requested: bool | None) -> bool:
    return select_native_module(requested) is not None
