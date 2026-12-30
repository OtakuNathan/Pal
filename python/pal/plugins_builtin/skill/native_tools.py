"""Skill provider. Only the installed public resident receives write custody."""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from pathlib import Path
from typing import Any

from pal.control.contracts import ControlAction, ControlCommandInvocation, ControlCommandSpec
from pal.core.control_action_registry import ControlActionSpec
from pal.plugins.native_controls import reply
from pal.skill.guidance import SKILL_GUIDE
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import (
    FacetDeveloperGuide,
    FacetApprovalPolicy,
    FacetObserver,
    FacetToolDescriptor,
    FacetToolHandler,
    FacetToolSession,
)
from pal.foundation import PalV2Database
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import FacetRegister, NativeToolMountError, mount_native_tool_provider
from pal.plugins_builtin.skill.delivery import SkillDelivery
from pal.plugins_builtin.skill.review import Reviews
from pal.skill import SkillService
from pal.skill.capabilities import SkillIntrospectionProvider
from pal.skill.models import SkillModel
from pal.skill.native_publication import TOPIC, publish_declarations
from pal.skill.repository import SkillRepository


NATIVE_SKILL_ALIASES = ("inject_skill", "inspect_skill_state", "read_skill", "search_skills")
_WRITES = ("prepare_skill_candidate", "update_skill")


def _deny_approval(descriptor: FacetToolDescriptor, args: dict[str, Any], ctx: dict[str, Any]) -> bool:
    # No admitted skill action is approval-gated. If one is ever declared
    # so, it fails closed instead of running on an unset policy.
    return False


PAL_TOOL_FACET_API = 3


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount the real builtin skill read tools for one private runtime root."""
    return _mount(register, runtime_root, set_approval_policy, writable=False)


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[FacetApprovalPolicy], None], *, enabling: bool = False, bind=None) -> FacetToolSession:
    check_service_root(runtime_root, "skill", enabling=enabling)
    return _mount(register, runtime_root, set_approval_policy, writable=True, bind=bind)


def _mount(register: FacetRegister, runtime_root: Path, set_approval_policy: Callable[[FacetApprovalPolicy], None],
           *, writable: bool, bind=None) -> FacetToolSession:
    owner = PalV2Database(Path(runtime_root) / "pal.sqlite3", read_only=not writable)
    try:
        # A plugin reload or another runtime can rebind the shared model.
        # This reader must never mutate or consult that process-wide binding.
        class MountedSkill(SkillModel):
            class Meta:
                database = owner.peewee_db
                table_name = "behavior_skills"

        if writable:
            owner.peewee_db.create_tables((MountedSkill,), safe=True)
        repository = SkillRepository(model=MountedSkill)
        repository.list_skills()
    except BaseException as error:
        owner.close()
        raise NativeToolMountError(f"skill: its table is not readable under {runtime_root}: {error}") from error
    reviews = None
    try:
        set_approval_policy(_deny_approval)
        delivery = SkillDelivery(repository, owner, runtime_root) if writable else None

        reviews = Reviews(delivery) if delivery else None
        if bind and reviews:
            bind(reviews)

        def publish(descriptor: FacetToolDescriptor, handler: FacetToolHandler) -> None:
            if descriptor.alias == "inject_skill":
                descriptor = replace(descriptor, context_purpose="prompt_context")
            if reviews and descriptor.alias == "prepare_skill_candidate":
                handler = reviews.prepare
            elif reviews and descriptor.alias == "inspect_skill_state":
                handler = reviews.inspect(handler)
            elif delivery is not None and descriptor.alias in _WRITES:
                handler = delivery.wrap(handler)
            register(descriptor, handler)

        service = SkillService(repository=delivery or repository)
        provider = SkillIntrospectionProvider(service=service)
        publication = publish_declarations(provider.declared_skills()) if delivery else None
        session = mount_native_tool_provider(
            publish,
            provider,
            run_coroutines=writable,
            module_id="skill",
            lifecycle_scope=MODULE_TIER_DETACHABLE,
            detachable=True,
            actions=NATIVE_SKILL_ALIASES + (_WRITES if delivery else ()),
            custody=dict.fromkeys(_WRITES, delivery.custody) if delivery else None,
        )
    except BaseException:
        if reviews:
            reviews.close()
        owner.close()
        raise

    def close() -> None:
        try:
            if reviews:
                reviews.close()
            if session.close is not None:
                session.close()
        finally:
            owner.close()

    def parse(invocation: ControlCommandInvocation) -> ControlAction:
        return ControlAction("skill_review", "skill", args={"origin": invocation.control_scope, "argv": invocation.argv})

    async def reopen(action: ControlAction) -> None:
        argv, origin = action.args["argv"], action.args["origin"]
        if len(argv) > 1:
            await reply(action, "Usage: /skill_review [candidate_id]")
        elif not reviews or len(origin) != 3:
            await reply(action, "Open /skill_review on the original interactive channel.")
        elif reviews.select(("task_card_skill_list", "reopen", argv[0] if argv else None, *origin)) == 1:
            await reply(action, "Skill review requested.")
        else:
            await reply(action, "No matching pending Skill review in this conversation.")

    return FacetToolSession(close=close,
                            control_commands=(ControlCommandSpec(name="skill_review", handler=parse,
                                description="Reopen a pending Skill review", usage="/skill_review [candidate_id]"),) if reviews and bind else (),
                            control_action_handlers={"skill_review": ControlActionSpec(reopen)} if reviews and bind else {},
                            events=reviews.events if reviews and bind else None, search_records=session.search_records, publication=publication,
                            developer_guides=(FacetDeveloperGuide("skill_guide", "Skill Guide", SKILL_GUIDE, 72),),
                            observer=FacetObserver(TOPIC, delivery.declarations.bind) if delivery else None)
