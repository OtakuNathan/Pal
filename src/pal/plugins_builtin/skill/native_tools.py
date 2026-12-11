"""Native Portal tool facet provider for the real builtin skill plugin.

The plugin owns its data. It reads its `behavior_skills` table through the
legacy repository over a read-only connection to the runtime root's database,
and imports no native reader: a plugin never imports `_pal_native_resident`.

The facet publishes the plugin's search and read actions. Two kinds of
action are named here as off the native surface: ``inject_skill``, whose
manual travels as a context message the facet does not deliver yet (it
returns a success text and nothing follows, so it is not published until the
kernel's generic context-injection action exists), and ``assimilate`` with
the candidate writes, which need an LLM owner and delivery custody.
"""
from __future__ import annotations

from collections.abc import Callable
from pathlib import Path
from typing import Any

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy,
    FacetToolDescriptor,
    FacetToolHandler,
    FacetToolSession,
)
from pal.foundation import PalV2Database
from pal.plugins_builtin.native_tool_support import NativeToolMountError, mount_native_tool_provider
from pal.skill import SkillService
from pal.skill.capabilities import SkillIntrospectionProvider
from pal.skill.models import SkillModel
from pal.skill.repository import SkillRepository


NATIVE_SKILL_ALIASES = ("inspect_skill_state", "read_skill", "search_skills")


def _deny_approval(descriptor: FacetToolDescriptor, args: dict[str, Any], ctx: dict[str, Any]) -> bool:
    # No admitted skill read action is approval-gated. If one is ever declared
    # so, it fails closed instead of running on an unset policy.
    return False


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount the real builtin skill read tools for one private runtime root."""
    database = PalV2Database(Path(runtime_root) / "pal.sqlite3", read_only=True)
    try:
        database.initialize((SkillModel,))
        repository = SkillRepository()
        # The table must be readable before anything is published.
        repository.list_skills()
    except BaseException as error:
        database.close()
        raise NativeToolMountError(f"skill: its table is not readable under {runtime_root}: {error}") from error
    set_approval_policy(_deny_approval)
    session = mount_native_tool_provider(
        register,
        SkillIntrospectionProvider(service=SkillService(repository=repository, runtime_root=Path(runtime_root))),
        module_id="skill",
        lifecycle_scope=MODULE_TIER_DETACHABLE,
        detachable=True,
        actions=NATIVE_SKILL_ALIASES,
    )

    def close() -> None:
        if session.close is not None:
            session.close()
        database.close()

    return FacetToolSession(close=close, search_records=session.search_records)
