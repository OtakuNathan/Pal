"""Native Portal tool facet provider for the real builtin skill plugin.

The plugin owns its data. It reads its `behavior_skills` table through the
legacy repository over a read-only connection to the runtime root's database,
and imports no native reader: a plugin never imports `_pal_native_resident`.

The facet publishes the plugin's search, read and injection actions.
``inject_skill`` declares its manual as context: the kernel publishes it on
the user's side of the conversation once the batch's results are complete.
One kind of action is named here as off the native surface: ``assimilate``
with the candidate writes, which need an LLM owner and delivery custody.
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


NATIVE_SKILL_ALIASES = ("inject_skill", "inspect_skill_state", "read_skill", "search_skills")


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
    owner = PalV2Database(Path(runtime_root) / "pal.sqlite3", read_only=True)
    try:
        # A plugin reload or another runtime can rebind the shared model.
        # This reader must never mutate or consult that process-wide binding.
        class MountedSkill(SkillModel):
            class Meta:
                database = owner.peewee_db
                table_name = "behavior_skills"

        repository = SkillRepository(model=MountedSkill)
        repository.list_skills()
    except BaseException as error:
        owner.close()
        raise NativeToolMountError(f"skill: its table is not readable under {runtime_root}: {error}") from error
    try:
        set_approval_policy(_deny_approval)
        session = mount_native_tool_provider(
            register,
            SkillIntrospectionProvider(service=SkillService(repository=repository, runtime_root=Path(runtime_root))),
            module_id="skill",
            lifecycle_scope=MODULE_TIER_DETACHABLE,
            detachable=True,
            actions=NATIVE_SKILL_ALIASES,
        )
    except BaseException:
        owner.close()
        raise

    def close() -> None:
        try:
            if session.close is not None:
                session.close()
        finally:
            owner.close()

    return FacetToolSession(close=close, search_records=session.search_records)
