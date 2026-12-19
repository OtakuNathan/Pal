from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Any

from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, EffectReceipt
from pal.foundation.diagnostics import exception_reason
from pal.shared import RuntimeStatus
from pal.shared.text_search import jieba_search_terms
from pal.shared.prompt_rendering import render_xml_block
from pal.shared.result_rendering import render_titled_structured_for_llm
from pal.shared.tool_protocol import ToolContextMessageIR
from pal.skill.service import SkillInputError, SkillService


def _skill_failure(service: SkillService, action: str, exc: Exception) -> CapabilityResult:
    rejected = isinstance(exc, SkillInputError)
    structured = {"reason": "invalid_request" if rejected else f"{action}_failed",
                  "error_code": "invalid_request" if rejected else f"skill_{action}_failed",
                  "error": exception_reason(exc)}
    if rejected:
        structured.update(kind="rejected", retry="correct_input")
    elif action in {"commit", "update"}:
        structured["retry"] = "reconcile_first"
    return CapabilityResult(
        status=RuntimeStatus.INVALID if rejected else RuntimeStatus.ERROR,
        text=f"skill {action} failed",
        structured=structured,
        llm_text=_render_skill_tool_payload(service, f"Skill {action} failed", structured),
        effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED) if rejected else None,
        recovery_hint=("Inspect the skill record and its stored file before retrying; either may already have changed."
                       if not rejected and action in {"commit", "update"} else
                       "Correct the reported skill input before trying again." if rejected else
                       "Use inspect_skill_state to check for an existing candidate before preparing another one."
                       if action == "assimilation" else "Check the skill state and the reported cause before continuing."),
    )


def skill_summary_dict(skill) -> dict[str, Any]:
    return {
        "skill_id": skill.skill_id,
        "title": skill.title,
        "summary": skill.summary,
        "status": skill.status,
        "enabled": skill.enabled,
        "active": skill.active,
        "use_when": skill.use_when,
        "avoid_when": skill.avoid_when,
        "activation_terms": list(skill.activation_terms),
        "capability_refs": list(skill.capability_refs),
        "version": skill.version,
        "updated_at": skill.updated_at,
    }


def skill_read_dict(skill, *, include_manual: bool = False) -> dict[str, Any]:
    payload = skill_summary_dict(skill)
    payload.update(
        {
            "applicability_star": skill.applicability_star.to_dict(),
            "sanitization_notes": list(skill.sanitization_notes),
            "source_format": skill.source_format,
            "source_refs": list(skill.source_refs),
            "metadata": dict(skill.metadata),
        }
    )
    if include_manual:
        payload["manual_text"] = skill.manual_text
    else:
        payload["manual_chars"] = len(skill.manual_text)
        payload["manual_text"] = "[omitted; call inject_skill or read with include_manual=true if needed]"
    return payload


@dataclass
class SkillAssimilateTool:
    service: SkillService

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        _ = args
        structured = {"reason": "async_required", "tool": "prepare_skill_candidate"}
        return CapabilityResult(
            status=RuntimeStatus.INVALID,
            text="prepare_skill_candidate requires an active async turn context.",
            structured=structured,
            llm_text=_render_skill_tool_payload(self.service, "Skill assimilation unavailable", structured),
        )

    async def ainvoke(self, args: dict[str, Any], **kwargs: Any) -> CapabilityResult:
        _ = kwargs
        try:
            candidate = await self.service.assimilate_async(args)
        except Exception as exc:
            return _skill_failure(self.service, "assimilation", exc)
        structured = candidate.to_dict()
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text="skill candidate created",
            structured=structured,
            llm_text=_render_skill_tool_payload(self.service, "Skill candidate", structured),
        )


@dataclass
class SkillCommitTool:
    service: SkillService

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        try:
            structured = self.service.commit_candidate(args)
        except Exception as exc:
            return _skill_failure(self.service, "commit", exc)
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text="skill committed",
            structured=structured,
            llm_text=_render_skill_tool_payload(self.service, "Skill committed", structured),
        )


@dataclass
class SkillUpdateTool:
    service: SkillService

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        try:
            previous = self.service.repository.get_skill(str(args.get("skill_id") or ""))
            skill = self.service.update_skill(args)
        except Exception as exc:
            return _skill_failure(self.service, "update", exc)
        changed = previous is None or skill.version != previous.version
        structured = {"skill": skill.to_dict(), "changed": changed}
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text="skill updated" if changed else "skill unchanged",
            structured=structured,
            llm_text=_render_skill_tool_payload(self.service, "Skill updated" if changed else "Skill unchanged", structured),
        )


@dataclass
class SkillDisableTool:
    service: SkillService

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        skill_id = str(args.get("skill_id") or "").strip()
        skill = self.service.disable_skill(skill_id)
        if skill is None:
            structured = {"reason": "skill_not_found", "skill_id": skill_id}
            return CapabilityResult(
                status=RuntimeStatus.NOT_FOUND,
                text="skill not found",
                structured=structured,
                llm_text=_render_skill_tool_payload(self.service, "Skill disable failed", structured),
            )
        structured = {"skill": skill.to_dict()}
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text="skill disabled",
            structured=structured,
            llm_text=_render_skill_tool_payload(self.service, "Skill disabled", structured),
        )


@dataclass
class SkillSearchTool:
    service: SkillService

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        query = str(args.get("query") or "").strip().lower()
        if not query:
            structured = {"reason": "invalid_request", "field": "query"}
            return CapabilityResult(
                status=RuntimeStatus.INVALID,
                text="query is required",
                structured=structured,
                llm_text=_render_skill_tool_payload(self.service, "Skill search failed", structured),
            )
        status_filter = str(args.get("status") or "active").strip()
        top_k = max(1, int(args.get("top_k") or 5))
        skills = self.service.repository.list_skills()
        if status_filter and status_filter != "all":
            skills = tuple(skill for skill in skills if skill.status == status_filter)
        ranked = []
        for skill in skills:
            score, reason, avoid_overlap = _skill_search_score(skill, query)
            if score <= 0:
                continue
            hit = {
                **skill_summary_dict(skill),
                "name": skill.skill_id,
                "score": round(score, 4),
                "match_reason": reason,
                "manual_chars": len(skill.manual_text),
                "injectable": bool(skill.active),
            }
            if avoid_overlap:
                hit["avoid_when_overlap"] = True
            ranked.append(hit)
        ranked.sort(key=lambda item: (item["skill_id"].lower() != query, -float(item["score"]), str(item["skill_id"])))
        hits = ranked[:top_k]
        structured = {"hits": hits, "count": len(hits)}
        has_injectable_hit = any(bool(hit.get("injectable")) for hit in hits)
        if has_injectable_hit:
            structured["next_action"] = "Reuse an applicable manual already in context. Call inject_skill by name only when a matched active skill is needed and its manual is missing; metadata-only lookup needs no injection."
        llm_text = _render_skill_tool_payload(self.service, "Skill search", structured)
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text=f"found {len(hits)} skill(s)",
            structured=structured,
            llm_text=llm_text,
        )


@dataclass
class SkillReadTool:
    service: SkillService

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        skill_id = str(args.get("skill_id") or "").strip()
        include_manual = bool(args.get("include_manual", False))
        skill = self.service.repository.get_skill(skill_id)
        if skill is None:
            structured = {"reason": "skill_not_found", "skill_id": skill_id}
            return CapabilityResult(
                status=RuntimeStatus.NOT_FOUND,
                text="skill not found",
                structured=structured,
                llm_text=_render_skill_tool_payload(self.service, "Skill read failed", structured),
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NONE),
            )
        structured = {"skill": skill_read_dict(skill, include_manual=include_manual)}
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text="skill read",
            structured=structured,
            llm_text=_render_skill_tool_payload(self.service, "Skill read", structured),
        )


@dataclass
class SkillInjectTool:
    service: SkillService

    def invoke(self, args: dict[str, Any]) -> CapabilityResult:
        return self._inject(args)

    async def ainvoke(self, args: dict[str, Any], **kwargs: Any) -> CapabilityResult:
        _ = kwargs
        return self._inject(args)

    def _inject(self, args: dict[str, Any]) -> CapabilityResult:
        skill_id = str(args.get("skill_id") or "").strip()
        if not skill_id:
            structured = {"reason": "invalid_request", "field": "skill_id"}
            return CapabilityResult(
                status=RuntimeStatus.INVALID,
                text="skill_id is required",
                structured=structured,
                llm_text=_render_skill_tool_payload(self.service, "Skill injection failed", structured),
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NONE),
            )
        skill = self.service.inject_skill(skill_id)
        if skill is None:
            structured = {"reason": "skill_not_found_or_inactive", "skill_id": skill_id}
            return CapabilityResult(
                status=RuntimeStatus.NOT_FOUND,
                text="skill not found or inactive",
                structured=structured,
                llm_text=_render_skill_tool_payload(self.service, "Skill injection failed", structured),
                effect_receipt=EffectReceipt(outcome=EffectOutcome.NONE),
            )
        structured = {
            "skill_id": skill.skill_id,
            "title": skill.title,
            "summary": skill.summary,
            "status": skill.status,
            "use_when": skill.use_when,
            "avoid_when": skill.avoid_when,
            "applicability_star": skill.applicability_star.to_dict(),
            "manual_text": skill.manual_text,
            "capability_refs": list(skill.capability_refs),
        }
        return CapabilityResult(
            status=RuntimeStatus.OK,
            text="skill injected",
            structured=structured,
            llm_text=(
                f'Skill "{skill.skill_id}" loaded; its manual follows in '
                "<skill> conversation context."
            ),
            context_messages=(
                ToolContextMessageIR(
                    content=render_xml_block(
                        "skill",
                        _render_injected_skill_for_llm(_project_skill_payload(self.service, structured)),
                    ),
                    semantic_kind="runtime_context_skill",
                    metadata={
                        "skill_id": skill.skill_id,
                        "title": skill.title,
                        "pal_authored": True,
                    },
                ),
            ),
        )


def _render_injected_skill_for_llm(payload: dict[str, Any]) -> str:
    lines = ["Injected skill:", "Reference material; follow higher-priority system/developer/user instructions."]
    title = str(payload.get("title") or "").strip()
    skill_id = str(payload.get("skill_id") or "").strip()
    summary = str(payload.get("summary") or "").strip()
    use_when = str(payload.get("use_when") or "").strip()
    avoid_when = str(payload.get("avoid_when") or "").strip()
    manual = str(payload.get("manual_text") or "").strip()
    capability_refs = [str(item).strip() for item in list(payload.get("capability_refs") or []) if str(item).strip()]
    if title:
        lines.append(f"Title: {title}")
    if skill_id:
        lines.append(f"Skill id: {skill_id}")
    if summary:
        lines.append(f"Summary: {summary}")
    if use_when:
        lines.append(f"Use when: {use_when}")
    if avoid_when:
        lines.append(f"Avoid when: {avoid_when}")
    if capability_refs:
        lines.append(f"Capability refs: {', '.join(capability_refs)}")
    if manual:
        lines.extend(["", "Manual:", manual])
    return "\n".join(lines).strip()


def _render_skill_tool_payload(service: SkillService, title: str, structured: Any) -> str:
    return render_titled_structured_for_llm(title, _project_skill_payload(service, structured))


def _project_skill_payload(service: SkillService, value: Any) -> Any:
    # Only declared capability references are tool identities. Manuals, IDs,
    # paths and arbitrary metadata must retain their original literal values.
    if not isinstance(value, dict):
        return value
    result = dict(value)
    runtime = service.execution_runtime
    if runtime is not None and "capability_refs" in result:
        result["capability_refs"] = [runtime.project_llm_text(ref) for ref in result["capability_refs"]]
    if isinstance(result.get("skill"), dict):
        result["skill"] = _project_skill_payload(service, result["skill"])
    if isinstance(result.get("hits"), list):
        result["hits"] = [_project_skill_payload(service, {
            key: item for key, item in hit.items() if key not in {"score", "match_reason"}
        }) for hit in result["hits"]]
    return result


_SEARCH_STOP_WORDS = frozenset("a an the and or to of for in on at by with from as is are be using use".split())


def _skill_search_terms(text: str) -> set[str]:
    terms = set(jieba_search_terms(text.lower()))
    # Preserve exact identifiers while also matching their meaningful components.
    terms.update(part for term in tuple(terms) for part in re.split(r"[_.-]+", term))
    return terms - _SEARCH_STOP_WORDS - {""}


def _skill_search_score(skill, query: str) -> tuple[float, str, bool]:
    terms = _skill_search_terms(query)
    if not terms:
        return 0.0, "", False
    strong_fields = _skill_search_terms(" ".join((skill.skill_id, skill.title, " ".join(skill.activation_terms))))
    star = skill.applicability_star
    normal_fields = _skill_search_terms(" ".join((
        skill.summary, skill.use_when, star.situation, star.task, star.action, star.result,
        " ".join(skill.capability_refs),
    )))
    avoid_fields = _skill_search_terms(str(skill.avoid_when or ""))
    strong_hits = len(terms & strong_fields)
    normal_hits = len(terms & normal_fields)
    avoid_hits = len(terms & avoid_fields)
    raw = strong_hits * 3.0 + normal_hits - avoid_hits * 0.75
    score = max(0.0, raw / (len(terms) * 3))
    if query.strip().lower() == skill.skill_id.lower():
        score = max(1.0, score)
    reasons = []
    if strong_hits:
        reasons.append(f"{strong_hits} strong field match(es)")
    if normal_hits:
        reasons.append(f"{normal_hits} applicability/summary match(es)")
    if avoid_hits:
        reasons.append(f"{avoid_hits} avoid_when overlap(s)")
    return score, "; ".join(reasons), bool(avoid_hits)
