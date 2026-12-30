"""Keep a skill proposal private until the resident publishes its tool result."""
from __future__ import annotations

from contextvars import ContextVar
from dataclasses import dataclass, replace
import inspect
import json
from pathlib import Path
from tempfile import NamedTemporaryFile
from typing import Any

from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import FacetDeliveryHandle, FacetToolHandler, FacetToolOutcome
from pal.foundation import PalV2Database
from pal.skill.contracts import SKILL_SOURCE_DECLARED, SkillDescriptor
from pal.plugins_builtin.skill.declarations import Declaration, Declarations
from pal.skill.repository import SkillRepository
from pal.skill.service import SkillInputError, _safe_skill_id


@dataclass
class _Proposal:
    key: str | None = None
    observed: SkillDescriptor | None = None
    stored: SkillDescriptor | None = None
    declaration: Declaration | None = None
    projected: SkillDescriptor | None = None


class SkillDelivery(SkillRepository):
    def __init__(self, repository: SkillRepository, owner: PalV2Database, root: Path):
        super().__init__(model=repository.model)
        self.store = repository
        self.declarations = Declarations(repository)
        self.owner = owner
        self.root = root
        self.current: ContextVar[_Proposal | None] = ContextVar("skill_proposal", default=None)

    def wrap(self, handler: FacetToolHandler) -> FacetToolHandler:
        async def invoke(args: dict[str, Any], ctx: dict[str, Any]) -> FacetToolOutcome:
            token = self.current.set(_Proposal())
            try:
                outcome = handler(args, ctx)
                if inspect.isawaitable(outcome):
                    outcome = await outcome
                # The compiled output contract may reject a successful handler.
                # No disk state exists until delivery, so discard the proposal.
                return outcome if outcome.ok else replace(outcome, delivery=None)
            finally:
                self.current.reset(token)
        return invoke

    def list_skills(self, *, enabled_only: bool = False, active_only: bool = False) -> tuple[SkillDescriptor, ...]:
        return self.declarations.list_skills(enabled_only=enabled_only, active_only=active_only)

    def get_skill(self, skill_id: str) -> SkillDescriptor | None:
        proposal = self.current.get()
        if proposal is not None and proposal.key is not None:
            if proposal.key != skill_id:
                raise SkillInputError("skill identity changed during delivery")
            return proposal.observed
        stored = self.store.get_skill(skill_id)
        current = stored
        declaration = None
        if stored is None or stored.source_kind == SKILL_SOURCE_DECLARED:
            declaration = self.declarations.get(skill_id)
            current = declaration.value if declaration else None
        if proposal is not None:
            proposal.key = skill_id
            proposal.observed = current
            proposal.stored = stored
            proposal.declaration = declaration
        return current

    def mark_deprecated(self, skill_id: str) -> SkillDescriptor | None:
        # Replacement publishes one final row, never an intermediate deprecation.
        return self.get_skill(skill_id)

    def upsert_skill(self, descriptor: SkillDescriptor) -> SkillDescriptor:
        proposal = self.current.get()
        if proposal is None or proposal.projected is not None:
            raise RuntimeError("skill write outside a single delivery")
        previous = self.get_skill(descriptor.skill_id)
        proposal.projected = self.store.preview_skill(descriptor, previous)
        return proposal.projected

    def custody(self, result: CapabilityResult) -> FacetDeliveryHandle | None:
        proposal = self.current.get()
        if result.status != "ok":
            return None
        if proposal is None or proposal.projected is None:
            if (result.structured or {}).get("changed") is False:
                return None
            raise RuntimeError("skill result has no prepared write")
        previous, skill = proposal.observed, proposal.projected

        def commit() -> bool:
            declaration = proposal.declaration
            if declaration is not None and declaration.value != previous:
                return False
            if not self._commit(proposal.stored, skill):
                return False
            if declaration is not None and skill.source_kind == SKILL_SOURCE_DECLARED:
                declaration.value = skill
            return True

        return FacetDeliveryHandle(commit=commit, abort=lambda: None)

    def _commit(self, previous: SkillDescriptor | None, skill: SkillDescriptor, finalize=None) -> bool:
        directory = self.root / "SKILL" / _safe_skill_id(skill.skill_id)
        target = directory / "skill.json"
        data = json.dumps(skill.to_dict(), ensure_ascii=False, indent=2, sort_keys=True, allow_nan=False).encode()
        published = False
        prior = None
        try:
            with self.owner.peewee_db.atomic("IMMEDIATE"):  # type: ignore[no-untyped-call]  # Peewee transaction
                if self.store.get_skill(skill.skill_id) != previous:
                    return False
                if directory.parent.is_symlink() or directory.is_symlink() or target.is_symlink():
                    return False
                directory.mkdir(parents=True, exist_ok=True)
                if target.exists():
                    if not target.is_file() or previous is None:
                        return False
                    prior = target.read_bytes()
                    if json.loads(prior).get("skill_id") != skill.skill_id:
                        return False
                if self.store.upsert_skill(skill) != skill:
                    raise RuntimeError("skill storage projection changed")
                _publish(target, data)
                published = True
                if finalize is not None:
                    finalize()
        except BaseException:
            if published:
                if prior is None:
                    target.unlink()
                else:
                    _publish(target, prior)
            raise
        return True


def _publish(target: Path, data: bytes) -> None:
    with NamedTemporaryFile(dir=target.parent, delete=False) as stream:
        temp = Path(stream.name)
        try:
            stream.write(data)
            stream.close()
            temp.replace(target)
        finally:
            temp.unlink(missing_ok=True)
