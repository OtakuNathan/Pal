"""Skill reads and resident-only delivery through the native facet."""
from tests import native_facet_calls as fixture_calls
from dataclasses import replace
import json
from pathlib import Path
import subprocess
import sys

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


def test_native_skill_mount_does_not_load_python_generation_codecs():
    # Collection already imported the legacy oracle in this interpreter.
    subprocess.run([sys.executable, "-c", """
import sys
import pal.plugins_builtin.skill.native_tools
loaded = sorted(name for name in sys.modules
                if name == "pal.llm.contracts" or name.startswith("pal.llm.shapes"))
assert not loaded, loaded
"""], check=True, timeout=30, cwd=Path(__file__).resolve().parents[1] / "python")


SKILL_ALIASES = ["inject_skill", "inspect_skill_state", "read_skill", "search_skills"]
CHECKLIST_ALIASES = ["close_checklist", "complete_checklist_step", "read_checklist", "upsert_checklist"]
FIXTURE_SKILL = SkillDescriptor(
    skill_id="deploy-checks", module_id="plugin", title="Deploy checks", summary="Run the deploy checks before a release.",
    manual_text="Run the deploy checks, then read every result.", activation_terms=("deploy", "release"),
    capability_refs=("shell",), use_when="A release is about to be deployed.", avoid_when="No release is planned.",
)


# Installed residents rebuild declarations and retain user-authored rows.
USER_SKILL = replace(FIXTURE_SKILL, source_kind="instructed")


def _root(path: Path, *, database: bool, skill: bool, initial: SkillDescriptor = FIXTURE_SKILL) -> Path:
    """A runtime root; its database, when present, is closed by its writer."""
    path.mkdir(parents=True, exist_ok=True)
    if database:
        db = PalV2Database(path / "pal.sqlite3")
        db.initialize([SkillModel] if skill else [LLMEndpointModel, PalRuntimeSettingModel])
        try:
            if skill:
                SkillRepository().upsert_skill(initial)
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
    return fixture_calls.invoke_tool_facet(
        str(root), ("turn-1", f"call-{tool['alias']}", tool["alias"], tool["canonical"], json.dumps(arguments), mode, 0, 0, 1),
    )


def test_skill_read_tools_run_through_the_facet_session(native_module, tmp_path):
    root = _root(tmp_path, database=True, skill=True)
    assert facet.open_tool_facet(str(root)) == 0
    tools = {tool["alias"]: tool for tool in json.loads(facet.describe_tool_facet(str(root)))["tools"]}
    assert sorted(tools) == sorted([*SKILL_ALIASES, *CHECKLIST_ALIASES])
    # An ordinary reader never acquires the resident write attachment.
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


@pytest.fixture
def resident_skills(tmp_path):
    root = _root(tmp_path, database=True, skill=True, initial=USER_SKILL)
    owner = PalV2Database(root / "pal.sqlite3")
    owner.initialize([PalRuntimeSettingModel])
    owner.close()
    assert facet.open_installed_tool_facet(str(root), "", (("skill", "1.0.0"),)) == 0
    try:
        tools = {t["alias"]: t for t in json.loads(facet.describe_tool_facet(str(root)))["tools"]}
        assert all(tools[name]["mode"] == "indirect" for name in ("update_skill", "commit_skill_candidate"))
        yield root, tools
    finally:
        assert facet.close_tool_facet(str(root)) == 0


def test_resident_skill_update_custody(resident_skills):
    root, tools = resident_skills
    target = root / "SKILL/deploy-checks/skill.json"
    def update(title):
        reply = _invoke(root, tools["update_skill"], {"name": "deploy-checks", "patch": {"title": title}})
        assert reply[1] and reply[11], reply
        return reply[11]

    def title():
        return json.loads(_invoke(root, tools["read_skill"], {"name": "deploy-checks"})[4])["skill"]["title"]

    first, second = update("First"), update("Second")
    assert not target.exists() and title() == FIXTURE_SKILL.title
    assert fixture_calls.settle_tool_delivery_facet(str(root), first, 1) == 0
    assert fixture_calls.settle_tool_delivery_facet(str(root), first, 3) == 0
    assert fixture_calls.settle_tool_delivery_facet(str(root), second, 1) == 1
    assert fixture_calls.settle_tool_delivery_facet(str(root), second, 2) == 0
    assert fixture_calls.settle_tool_delivery_facet(str(root), update("Aborted"), 2) == 0
    assert title() == json.loads(target.read_text())["title"] == "First"


def _candidate():
    return {"candidate": {"decision": "accept", "skill": {
        "skill_id": "demo.check", "title": "Check release", "manual_text": "Check the version first.",
    }}}


def test_resident_skill_inline_commit_and_conflict(resident_skills):
    root, tools = resident_skills
    target = root / "SKILL/demo.check/skill.json"
    commit = tools["commit_skill_candidate"]
    for action in (2, 1):
        reply = _invoke(root, commit, _candidate())
        assert reply[1] and reply[11], reply
        assert not target.exists()
        assert fixture_calls.settle_tool_delivery_facet(str(root), reply[11], action) == 0
    assert fixture_calls.settle_tool_delivery_facet(str(root), reply[11], 3) == 0
    assert json.loads(target.read_text()) == json.loads(reply[4])["skill"]
    duplicate = _invoke(root, commit, _candidate())
    assert not duplicate[1] and not duplicate[11] and duplicate[13][1] == "not_started", duplicate
    replacement = _invoke(root, commit, {**_candidate(), "replace": True})
    assert replacement[1] and replacement[11], replacement
    assert fixture_calls.settle_tool_delivery_facet(str(root), replacement[11], 1) == 0
    assert fixture_calls.settle_tool_delivery_facet(str(root), replacement[11], 3) == 0
    assert json.loads(target.read_text())["version"] == 2


def test_resident_skill_file_failure_rolls_back_database(resident_skills, monkeypatch):
    from pal.plugins_builtin.skill import delivery
    root, tools = resident_skills
    reply = _invoke(root, tools["commit_skill_candidate"], _candidate())
    assert reply[1] and reply[11]

    def fail(*args):
        raise OSError("disk full")

    monkeypatch.setattr(delivery, "_publish", fail)
    assert fixture_calls.settle_tool_delivery_facet(str(root), reply[11], 1) == 1
    assert fixture_calls.settle_tool_delivery_facet(str(root), reply[11], 2) == 0
    assert not (root / "SKILL/demo.check/skill.json").exists()
    assert not _invoke(root, tools["read_skill"], {"name": "demo.check"})[1]


def test_installed_skill_discovery_explains_indirect_injection(tmp_path):
    from tests.isolated_demo.developer.test_native_active_tools import (
        _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    from tests.native_service_fixture import installed_services

    calls = [(tool, alias) for tool in ("search_tools", "man_tool") for alias in ("read_skill", "inject_skill")]
    requests = []

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index >= len(calls):
            return _text_reply("done", "Checked.")
        tool, alias = calls[index]
        args = {"domain": "skill", "query": alias} if tool == "search_tools" else {"name": alias}
        return _tool_calls_reply(f"step{index}", [(f"call{index}", tool, args)])

    server, url = _start_model_server(respond)
    try:
        with installed_services(tmp_path, url, "skill"):
            frames = _send_socket_turn(tmp_path / "pal.sock", "Inspect skill contracts.")
            assert len(requests) == len(calls) + 1, frames
    finally:
        server.shutdown()
        server.server_close()

    for index, (tool, alias) in enumerate(calls):
        message, = [m for m in requests[index + 1]["messages"] if m.get("tool_call_id") == f"call{index}"]
        body = _message_texts({"messages": [message]})
        assert "inject_skill through call_tool" in body, (tool, alias, body)
        if alias == "inject_skill":
            assert "Skip read_skill" in body


def test_installed_skill_commit_update_and_restart():
    import tempfile
    from tests.isolated_demo.developer.test_native_active_tools import (
        _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    from tests.native_service_fixture import installed_services

    requests = []

    def respond(req):
        requests.append(req)
        n = len(requests)
        operations = {
            1: ("commit_skill_candidate", _candidate()),
            2: ("update_skill", {"name": "demo.check", "patch": {"title": "Updated release check"}}),
            4: ("read_skill", {"name": "demo.check", "include_manual": True}),
        }
        if n in operations:
            alias, args = operations[n]
            return _tool_calls_reply(f"step{n}", [(f"call{n}", "call_tool", {"alias": alias, "arguments": args})])
        return _text_reply(f"done{n}", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            for restart in (False, True):
                with installed_services(root, url, "skill", restart=restart):
                    frames = _send_socket_turn(root / "pal.sock", "Inspect." if restart else "Save and edit.", f"id-{restart}")
                    assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
                assert len(requests) == (5 if restart else 3)
                assert "Updated release check" in _message_texts(requests[-1]), _message_texts(requests[-1])[-2000:]
                saved = json.loads((root / "sidecars/skill/SKILL/demo.check/skill.json").read_text())
                assert saved["title"] == "Updated release check" and saved["version"] == 2
            assert "Check the version first." in _message_texts(requests[-1])
            assert all(r["tools"] == requests[0]["tools"] for r in requests)
            assert "update_skill" not in {t["function"]["name"] for t in requests[0]["tools"]}
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("guard", ["role", "disabled"])
def test_skill_service_refuses_nonresident_writes(tmp_path, guard):
    import sqlite3

    root = _root(tmp_path, database=True, skill=True)
    if guard == "role":
        (root / "role_pack.json").write_text("{}")
    else:
        with sqlite3.connect(root / "pal.sqlite3") as db:
            db.execute("CREATE TABLE IF NOT EXISTS pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT)")
            db.execute("INSERT INTO pal_runtime_settings(setting_key,setting_value) VALUES('plugin.enabled:skill','false')")
    assert facet.open_installed_tool_facet(str(root), "", (("skill", "1.0.0"),)) != 0
    assert not (root / "SKILL").exists()


def test_skill_rejects_invalid_output_before_publication(resident_skills, monkeypatch):
    from pal.plugins_builtin import native_tool_support

    def fail(*args):
        raise TypeError("invalid output")

    monkeypatch.setattr(native_tool_support, "validate_output", fail)
    root, tools = resident_skills
    reply = _invoke(root, tools["commit_skill_candidate"], _candidate())
    assert not reply[1] and not reply[11]
    assert not (root / "SKILL").exists()


def test_skill_write_outputs_against_legacy(resident_skills, monkeypatch):
    import os
    import subprocess
    import sys

    checkout = os.getenv("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not checkout:
        pytest.skip("requires the pinned legacy checkout")
    root, tools = resident_skills
    operations = [
        ("commit_skill_candidate", _candidate()),
        ("update_skill", {"name": "demo.check", "patch": {"summary": "核对版本", "activation_terms": ["release"]}}),
        ("update_skill", {"name": "demo.check", "patch": {"enabled": False, "status": "disabled"}}),
        ("update_skill", {"name": "demo.check", "patch": {"enabled": True, "status": "active"}}),
    ]
    script = """
import json, sys
from pathlib import Path
import subprocess
import sys
sys.path.insert(0, sys.argv[1])
from pal.execution.contracts import CapabilityCall
from pal.foundation import PalV2Database
from pal.skill import service, repository
from pal.skill.models import SkillModel
from pal.skill.capabilities import SkillIntrospectionProvider
assert Path(service.__file__).is_relative_to(sys.argv[1])
service.utc_now = repository.utc_now = lambda: "fixed"
db = PalV2Database(Path("oracle.sqlite3"))
db.initialize([SkillModel])
try:
    provider = SkillIntrospectionProvider(service.SkillService(runtime_root=Path.cwd()))
    rows = []
    for alias, args in json.load(sys.stdin):
        action = provider.update if alias == "update_skill" else provider.commit
        reply = action(CapabilityCall(name=alias, args=args))
        rows.append(reply.structured)
    print(json.dumps(rows))
finally:
    db.close()
"""
    legacy = root / "oracle"
    legacy.mkdir()
    expected = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", script, str(Path(checkout).resolve() / "src")],
        input=json.dumps(operations), text=True, cwd=legacy,
    ))
    monkeypatch.setattr("pal.skill.service.utc_now", lambda: "fixed")
    monkeypatch.setattr("pal.skill.repository.utc_now", lambda: "fixed")
    actual = []
    for alias, args in operations:
        reply = _invoke(root, tools[alias], args)
        assert reply[1] and reply[11], reply
        assert fixture_calls.settle_tool_delivery_facet(str(root), reply[11], 1) == 0
        assert fixture_calls.settle_tool_delivery_facet(str(root), reply[11], 3) == 0
        actual.append(json.loads(reply[4]))
    assert actual == expected
    path = "SKILL/demo.check/skill.json"
    assert (root / path).read_bytes() == (legacy / path).read_bytes()


def test_skill_sanitizer_only_publishes_after_delivery(resident_skills):
    root, tools = resident_skills
    prepare = tools["prepare_skill_candidate"]
    request = ("turn-1", "prepare", prepare["alias"], prepare["canonical"],
               json.dumps({"source_text": "Run the test.", "desired_name": "demo.check"}), "indirect", 0, 0, 1)
    first = fixture_calls.invoke_tool_facet(str(root), request)
    assert len(first) == 2 and "sanitizer" in first[0], first
    assert json.loads(first[1])["desired_skill_id"] == "demo.check"

    def pending():
        state = _invoke(root, tools["inspect_skill_state"], {})
        return json.loads(state[4])["pending_candidates"]

    for action in (2, 1):
        result = fixture_calls.invoke_tool_facet(str(root), (*request, (True, json.dumps(_candidate()["candidate"]))))
        assert result[1] and result[11], result
        assert pending() == []
        assert fixture_calls.settle_tool_delivery_facet(str(root), result[11], action) == 0
    assert fixture_calls.settle_tool_delivery_facet(str(root), result[11], 3) == 0
    proposal = json.loads(result[4])
    assert pending()[0]["candidate_id"] == proposal["candidate_id"]
    for action in (2, 1):
        commit = _invoke(root, tools["commit_skill_candidate"], {"candidate_id": proposal["candidate_id"]})
        assert commit[1] and commit[11], commit
        assert len(pending()) == 1
        assert fixture_calls.settle_tool_delivery_facet(str(root), commit[11], action) == 0
    assert fixture_calls.settle_tool_delivery_facet(str(root), commit[11], 3) == 0
    assert pending() == []


@pytest.mark.parametrize("reply_kind", ["valid", "malformed", "unexpected_call"])
def test_installed_sanitizer_isolated_from_conversation(reply_kind):
    import re
    import tempfile
    from tests.isolated_demo.developer.test_native_active_tools import (
        _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    from tests.native_service_fixture import installed_services

    requests = []
    valid = reply_kind == "valid"

    def respond(req):
        requests.append(req)
        n = len(requests)
        if n == 1:
            return _text_reply("prior", "private-history-243")
        if n == 2:
            return _tool_calls_reply("start", [("prepare", "call_tool", {
                "alias": "prepare_skill_candidate", "arguments": {"source_text": "Verify this version.", "desired_name": "demo.check"},
            })])
        if n == 3:
            if reply_kind == "unexpected_call":
                return _tool_calls_reply("nested", [("wrong", "call_tool", {
                    "alias": "commit_skill_candidate", "arguments": _candidate(),
                })])
            text = json.dumps(_candidate()["candidate"]) if valid else "malformed-sanitizer-832"
            return _text_reply("sanitized", text)
        if n == 4 and valid:
            candidate = re.search(r"skill_candidate_[0-9a-f]{16}", _message_texts(req))
            if candidate:
                return _tool_calls_reply("save", [("save1", "call_tool", {
                    "alias": "commit_skill_candidate", "arguments": {"candidate_id": candidate.group()},
                })])
        return _text_reply(f"final{n}", "Finished.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "skill"):
                _send_socket_turn(root / "pal.sock", "Remember this prior turn.", "req-1")
                frames = _send_socket_turn(root / "pal.sock", "Now prepare a manual.", "req-2")
                visible = "".join(f.get("text") or "" for f in frames)
                assert "Finished." in visible, (frames, len(requests))
                assert "malformed-sanitizer-832" not in visible
            assert len(requests) == (5 if valid else 4), _message_texts(requests[-1])[-1200:]
            isolated = requests[2]
            assert not isolated.get("tools")
            assert isolated["temperature"] == 0.1
            assert isolated["max_tokens"] == 64  # The configured endpoint ceiling wins.
            assert "private-history-243" not in json.dumps(isolated)
            assert [m["role"] for m in isolated["messages"]] == ["system", "user"]
            assert "sanitizer" in _message_texts(isolated)
            assert "Verify this version." in _message_texts(isolated)
            assert "private-history-243" in _message_texts(requests[3])
            assert "Pal's skill assimilation sanitizer" not in _message_texts(requests[3])
            assert "malformed-sanitizer-832" not in _message_texts(requests[3])
            assert requests[1]["tools"] == requests[3]["tools"]
            target = root / "sidecars/skill/SKILL/demo.check/skill.json"
            assert target.exists() == valid
            if valid:
                assert json.loads(target.read_text())["manual_text"] == "Check the version first."
            elif reply_kind == "malformed":
                assert "sanitizer_invalid_json" in _message_texts(requests[3]), requests[3]["messages"][-1]
            else:
                assert "skill_assimilation_failed" in _message_texts(requests[3])
    finally:
        server.shutdown()
        server.server_close()


def test_sanitizer_material_and_candidate_against_legacy(resident_skills, monkeypatch):
    import os
    import subprocess
    import sys

    checkout = os.getenv("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not checkout:
        pytest.skip("requires the pinned legacy checkout")
    root, tools = resident_skills
    args = {
        "source_format": "skill_md", "source_text": "---\nname: 版本检查\nallowed-tools: example\n---\n检查版本。",
        "source_refs": ["local.md"], "source_metadata": {"license": "MIT"}, "desired_name": "demo.check",
    }
    raw = "```json\n" + json.dumps(_candidate()["candidate"]) + "\n```"
    script = """
import asyncio, json, sys
from pathlib import Path
import subprocess
import sys
sys.path[:0] = [str(Path(sys.argv[1]) / 'src'), sys.argv[1]]
from pal.execution.contracts import CapabilityCall
from pal.foundation import PalV2Database
from pal.llm import generation_result_from_values
from pal.skill import service
from pal.skill.models import SkillModel
from pal.skill.capabilities import SkillIntrospectionProvider
from tests.llm_fakes import NonStreamingLLM
assert Path(service.__file__).is_relative_to(sys.argv[1])
service.utc_now = lambda: "fixed"
args, raw, initial = json.load(sys.stdin)
class Model(NonStreamingLLM):
    async def respond(self, request):
        self.messages = [m.text for m in request.messages]
        return generation_result_from_values(text=raw, finish_reason="stop")
model = Model()
db = PalV2Database(Path("oracle.sqlite3"))
db.initialize([SkillModel])
try:
    runtime = service.SkillService(llm_runtime=model)
    runtime.repository.upsert_skill(service.SkillDescriptor(**initial))
    provider = SkillIntrospectionProvider(runtime)
    result = asyncio.run(provider.assimilate(CapabilityCall(name="op_skill_assimilate", args=args)))
    print(json.dumps([model.messages, result.structured]))
finally:
    db.close()
"""
    legacy = root / "oracle"
    legacy.mkdir()
    messages, expected = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-c", script, str(Path(checkout).resolve())],
        input=json.dumps([args, raw, {k: v for k, v in USER_SKILL.to_dict().items() if k != "applicability_star"}]), text=True, cwd=legacy,
    ))
    monkeypatch.setattr("pal.skill.service.utc_now", lambda: "fixed")
    prepare = tools["prepare_skill_candidate"]
    call = ("turn-1", "prep", prepare["alias"], prepare["canonical"], json.dumps(args), "indirect", 0, 0, 1)
    assert list(fixture_calls.invoke_tool_facet(str(root), call)) == messages
    result = fixture_calls.invoke_tool_facet(str(root), (*call, (True, raw)))
    assert result[1] and result[11], result
    assert json.loads(result[4]) == expected
    assert fixture_calls.settle_tool_delivery_facet(str(root), result[11], 2) == 0
