"""Keep a skill proposal private until the resident publishes its tool result."""
from __future__ import annotations

from contextvars import ContextVar
from dataclasses import dataclass, replace
import json
from pathlib import Path
from tempfile import NamedTemporaryFile
from typing import Any

from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import FacetDeliveryHandle, FacetToolHandler, FacetToolOutcome
from pal.foundation import PalV2Database
from pal.skill.contracts import SKILL_SOURCE_INSTRUCTED, SKILL_SOURCE_LEARNED, SKILL_STATUSES, SkillDescriptor
from pal.skill.repository import SkillRepository
from pal.skill.service import SkillInputError, _safe_skill_id


@dataclass
class _Proposal:
    alias: str
    replace: bool
    key: str | None = None
    observed: SkillDescriptor | None = None
    projected: SkillDescriptor | None = None


class SkillDelivery(SkillRepository):
    def __init__(self, repository: SkillRepository, owner: PalV2Database, root: Path):
        super().__init__(model=repository.model)
        self.store = repository
        self.owner = owner
        self.root = root
        self.current: ContextVar[_Proposal | None] = ContextVar("skill_proposal", default=None)

    def wrap(self, alias: str, handler: FacetToolHandler) -> FacetToolHandler:
        def invoke(args: dict[str, Any], ctx: dict[str, Any]) -> FacetToolOutcome:
            token = self.current.set(_Proposal(alias, args.get("replace") is True))
            try:
                outcome = handler(args, ctx)
                # The compiled output contract may reject a successful handler.
                # No disk state exists until delivery, so discard the proposal.
                return outcome if outcome.ok else replace(outcome, delivery=None)
            finally:
                self.current.reset(token)
        return invoke

    def get_skill(self, skill_id: str) -> SkillDescriptor | None:
        proposal = self.current.get()
        if proposal is None:
            return self.store.get_skill(skill_id)
        if proposal.key is None:
            proposal.observed = self.store.get_skill(skill_id)
            proposal.key = skill_id
        elif proposal.key != skill_id:
            raise SkillInputError("skill identity changed during delivery")
        return proposal.observed

    def mark_deprecated(self, skill_id: str) -> SkillDescriptor | None:
        # Replacement publishes one final row, never an intermediate deprecation.
        return self.get_skill(skill_id)

    def upsert_skill(self, descriptor: SkillDescriptor) -> SkillDescriptor:
        proposal = self.current.get()
        if proposal is None or proposal.projected is not None:
            raise RuntimeError("skill write outside a single delivery")
        previous = self.get_skill(descriptor.skill_id)
        if proposal.alias == "commit_skill_candidate":
            if previous is not None and not proposal.replace:
                raise SkillInputError("duplicate_skill_requires_update_or_replace")
            if (descriptor.source_kind not in {SKILL_SOURCE_INSTRUCTED, SKILL_SOURCE_LEARNED}
                    or not descriptor.title.strip() or not descriptor.manual_text.strip() or descriptor.version < 1
                    or descriptor.status not in SKILL_STATUSES or descriptor.skill_id != _safe_skill_id(descriptor.skill_id)):
                raise SkillInputError("invalid skill candidate")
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
        return FacetDeliveryHandle(commit=lambda: self._commit(previous, skill), abort=lambda: None)

    def _commit(self, previous: SkillDescriptor | None, skill: SkillDescriptor) -> bool:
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
