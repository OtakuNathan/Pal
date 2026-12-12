"""The real skill plugin's read tools on the native facet, through the plugin's own reader."""
from dataclasses import replace
import json
from pathlib import Path

import peewee
import pytest

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution import native_tool_facet as facet
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.native_tool_facet import FacetToolDescriptor, FacetToolHandler
from pal.execution.tool_registry import compile_registry_generation
from pal.foundation import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.plugins_builtin.native_tool_support import NativeToolMountError
from pal.plugins_builtin.skill import native_tools as skill_native_tools
from pal.skill import SkillService
from pal.skill.capabilities import SkillIntrospectionProvider
from pal.skill.contracts import SkillDescriptor
from pal.skill.models import SkillModel
from pal.skill.repository import SkillRepository
from tests.test_native_live_bridge import native_module  # noqa: F401


SKILL_ALIASES = ["inject_skill", "inspect_skill_state", "read_skill", "search_skills"]
CHECKLIST_ALIASES = ["close_checklist", "complete_checklist_step", "read_checklist", "upsert_checklist"]
FIXTURE_SKILL = SkillDescriptor(
    skill_id="deploy-checks", module_id="plugin", title="Deploy checks", summary="Run the deploy checks before a release.",
    manual_text="Run the deploy checks, then read every result.", activation_terms=("deploy", "release"),
    capability_refs=("shell",), use_when="A release is about to be deployed.", avoid_when="No release is planned.",
)


def _root(path: Path, *, database: bool, skill: bool) -> Path:
    """A runtime root; its database, when present, is closed by its writer."""
    path.mkdir(parents=True, exist_ok=True)
    if database:
        db = PalV2Database(path / "pal.sqlite3")
        db.initialize([SkillModel] if skill else [LLMEndpointModel, PalRuntimeSettingModel])
        try:
            if skill:
                SkillRepository().upsert_skill(FIXTURE_SKILL)
        finally:
            db.close()
    (path / "config").mkdir()
    (path / "config" / "native_tool_providers.json").write_text(
        json.dumps({"modules": ["pal.plugins_builtin.checklist.native_tools", "pal.plugins_builtin.skill.native_tools"]}),
        encoding="utf-8",
    )
    return path


def _invoke(root: Path, tool: dict, arguments: dict):
    mode = "indirect" if tool["mode"] == "indirect" else "direct"
    return facet.invoke_tool_facet(
        str(root), ("turn-1", f"call-{tool['alias']}", tool["alias"], tool["canonical"], json.dumps(arguments), mode, 0, 0, 1),
    )


def test_skill_read_tools_run_through_the_facet_session(native_module, tmp_path):
    root = _root(tmp_path, database=True, skill=True)
    assert facet.open_tool_facet(str(root)) == 0
    tools = {tool["alias"]: tool for tool in json.loads(facet.describe_tool_facet(str(root)))["tools"]}
    assert sorted(tools) == sorted([*SKILL_ALIASES, *CHECKLIST_ALIASES])
    # The three read actions and the injection are published; the candidate writes wait for an LLM owner and delivery custody.
    assert "inject_skill" in tools and not {"prepare_skill_candidate", "commit_skill_candidate", "update_skill"} & set(tools)

    # The published skill tools are the legacy compiled surface of those four actions.
    legacy = compile_registry_generation(generation_id=1, mounted_subtrees={"skill": compile_provider_subtree(
        SkillIntrospectionProvider(service=SkillService(repository=SkillRepository(), runtime_root=root)),
        module_id="skill", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
    )})
    for alias in SKILL_ALIASES:
        record = {**legacy.direct_aliases, **legacy.indirect_aliases}[alias]
        assert tools[alias]["canonical"] == record.canonical_path
        assert tools[alias]["description"] == record.compiled_description
        assert tools[alias]["mode"] == record.execution.invocation_mode.value

    found = _invoke(root, tools["search_skills"], {"query": "deploy"})
    assert found[0:3] == (True, True, "ok") and found[5] == "builtin:skill"
    assert json.loads(found[4])["hits"][0]["name"] == "deploy-checks"

    read = _invoke(root, tools["read_skill"], {"name": "deploy-checks", "include_manual": True})
    assert read[1] is True and "Run the deploy checks" in json.dumps(json.loads(read[4]), ensure_ascii=False)

    missing = _invoke(root, tools["read_skill"], {"name": "no-such-skill"})
    assert missing[1] is False and json.loads(missing[4])["reason"] == "skill_not_found"

    state = _invoke(root, tools["inspect_skill_state"], {})
    assert state[1] is True and json.loads(state[4])["skill_count"] == 1 and json.loads(state[4])["active_skill_count"] == 1

    # The injection declares its manual as context: the reply's last position carries it, as the kernel takes it.
    injected = _invoke(root, tools["inject_skill"], {"name": "deploy-checks"})
    assert injected[0:3] == (True, True, "ok") and "its manual follows in <skill> conversation context" in injected[3]
    assert len(injected) == 14 and injected[13][0] == "complete" and len(injected[12]) == 1
    content, semantic_kind, metadata, artifact_ids = injected[12][0]
    assert content.startswith("<skill") and "Run the deploy checks, then read every result." in content
    assert semantic_kind == "runtime_context_skill" and json.loads(metadata) == {"skill_id": "deploy-checks", "title": "Deploy checks", "pal_authored": True}
    assert artifact_ids == ()
    # A tool that declares nothing leaves the position empty, not absent.
    assert _invoke(root, tools["inspect_skill_state"], {})[12] == ()

    assert facet.close_tool_facet(str(root)) == 0


@pytest.mark.parametrize("fail_mount", [False, True])
def test_mounted_skill_repository_rejects_writes_and_closes(tmp_path, monkeypatch, fail_mount):
    root = _root(tmp_path, database=True, skill=True)
    captured = []
    mount = skill_native_tools.mount_native_tool_provider

    def capture(register, provider, **kwargs):
        captured.append(provider.service.repository)
        if fail_mount:
            raise RuntimeError("mount refused")
        return mount(register, provider, **kwargs)

    monkeypatch.setattr(skill_native_tools, "mount_native_tool_provider", capture)
    if fail_mount:
        with pytest.raises(RuntimeError, match="mount refused"):
            skill_native_tools.register_native_tools(lambda *_: None, root, lambda _: None)
    else:
        session = skill_native_tools.register_native_tools(lambda *_: None, root, lambda _: None)
        try:
            with pytest.raises(peewee.OperationalError, match="readonly"):
                captured[0].upsert_skill(replace(FIXTURE_SKILL, skill_id="another"))
        finally:
            session.close()
    assert captured[0].model._meta.database.is_closed()


@pytest.mark.parametrize("database, skill", [(False, False), (True, False)])
def test_a_root_without_a_readable_skill_table_refuses_the_provider_before_registering(tmp_path, database, skill):
    root = _root(tmp_path, database=database, skill=skill)
    registered: list[FacetToolDescriptor] = []
    with pytest.raises(NativeToolMountError, match="skill: its table is not readable"):
        skill_native_tools.register_native_tools(
            lambda descriptor, _handler: registered.append(descriptor), root, lambda policy: None,
        )
    assert registered == []


def test_skill_reader_retains_its_database_when_another_root_mounts(tmp_path):
    first = _root(tmp_path / "one", database=True, skill=True)
    other = _root(tmp_path / "two", database=True, skill=True)
    writer = PalV2Database(other / "pal.sqlite3")
    writer.initialize([SkillModel])
    try:
        SkillRepository().upsert_skill(replace(FIXTURE_SKILL, manual_text="Only for the second root."))
    finally:
        writer.close()
    active = []
    try:
        for root in (first, other):
            assert facet.open_tool_facet(str(root)) == 0
            active.append(root)
        for root, expected in ((first, FIXTURE_SKILL.manual_text), (other, "Only for the second root.")):
            tools = json.loads(facet.describe_tool_facet(str(root)))["tools"]
            read = next(tool for tool in tools if tool["alias"] == "read_skill")
            reply = _invoke(root, read, {"name": FIXTURE_SKILL.skill_id, "include_manual": True})
            assert reply[1] and expected in reply[4]
    finally:
        for root in reversed(active):
            assert facet.close_tool_facet(str(root)) == 0
