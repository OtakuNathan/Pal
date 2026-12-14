"""Cold binding of explicitly typed native ABI declarations.

A declaration is a domain-owned, statically spelled attribute read; this
boundary neither searches for methods nor invokes business operations.
The returned callable stays bound to that admitted artifact for its
owner's lifetime. Missing declarations and mismatched ABI versions fail
before a constructor can acquire resources.
"""
from __future__ import annotations

from collections.abc import Callable
from typing import ParamSpec, TypeVar

P = ParamSpec("P")
T = TypeVar("T")


def bind_native_factory(
    declaration: Callable[[], tuple[tuple[int, ...], Callable[P, T]]],
    versions: tuple[int, ...],
    failure: str,
) -> Callable[P, T]:
    try:
        actual, factory = declaration()
    except AttributeError as exc:
        raise RuntimeError(failure) from exc
    if actual != versions or not callable(factory):
        raise RuntimeError(failure)
    return factory


def require_native_version(declaration: Callable[[], int], version: int, failure: str) -> None:
    try:
        actual = declaration()
    except AttributeError as exc:
        raise RuntimeError(failure) from exc
    if actual != version:
        raise RuntimeError(failure)
