"""Declared skill membership follows exactly the selected native tool table."""
from tests import native_facet_calls as fixture_calls
from dataclasses import replace
import json
from pathlib import Path
import sqlite3
from tempfile import TemporaryDirectory

import pytest

from pal.execution import native_tool_facet as facet
from pal.foundation import PalV2Database
from pal.plugins.settings import PluginSettings
from pal.skill.models import SkillModel
from pal.skill.repository import SkillRepository
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services
from tests.test_native_mcp_tools import _server
from tests.test_native_skill_tools import USER_SKILL

BROWSER = "pal.plugins_builtin.web_fetch.native_tools"
SKILL = "pal.plugins_builtin.skill.native_tools"
PROMPT = "mcp_demo_prompt_brief"


def _invoke(root, generation, alias, args):
    tool = next(t for t in json.loads(facet.describe_tool_facet(root))["tools"] if t["alias"] == alias)
    return fixture_calls.invoke_tool_generation(root, generation, (
        "turn", "call", alias, tool["canonical"], json.dumps(args), tool["mode"], 0, 0, 1,
    ))


@pytest.mark.parametrize("first", [True, False])
def test_mount_order_withdrawal_rollback_and_stale_declarations(first):
    with TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        _server(root)
        candidates = (("skill", "1.0.0", True, (), True), ("web_fetch", "0.2.0"), ("lsp", "0.1.0"), ("mcp", "0.1.0"))
        if not first:
            candidates = tuple(reversed(candidates))
        for name, *_ in candidates:
            PluginSettings(root).set(f"plugin.enabled:{name}", True)
        owner = PalV2Database(root / "pal.sqlite3")
        owner.initialize([SkillModel])
        try:
            store = SkillRepository()
            store.upsert_skill(USER_SKILL)
            store.upsert_skill(replace(USER_SKILL, skill_id="obsolete", source_kind="declared"))
        finally:
            owner.close()
        (root / "config").mkdir(exist_ok=True)
        (root / "config/native_tool_providers.json").write_text(json.dumps({
            "modules": [f"pal.plugins_builtin.{name}.native_tools" for name, *_ in candidates],
        }))
        assert facet.open_installed_tool_facet(d, "", candidates) == 0
        try:
            def read(generation, name):
                return _invoke(d, generation, "read_skill", {"name": name, "include_manual": True})

            for name in ("pal.self.maintenance", "pal.web.browser", "pal.lsp.template.development", PROMPT, "deploy-checks"):
                reply = read(1, name)
                assert reply[1], reply
            assert not read(1, "obsolete")[1]
            declared = json.loads(read(1, PROMPT)[4])["skill"]
            assert declared["metadata"]["requires_render"] and not declared["metadata"]["auto_inject"]
            assert declared["capability_refs"] == ["render_mcp_demo_brief"]
            assert json.loads(fixture_calls.stage_tool_generation(d, 1, 2, BROWSER, False))["ok"]
            assert not read(2, "pal.web.browser")[1]
            assert read(1, "pal.web.browser")[1]
            assert read(2, PROMPT)[1]
            assert fixture_calls.release_tool_generation(d, 2) == 0
            assert read(1, "pal.web.browser")[1]
            with sqlite3.connect(root / "pal.sqlite3") as conn:
                assert conn.execute("SELECT skill_id FROM behavior_skills ORDER BY skill_id").fetchall() == [
                    ("deploy-checks",), ("obsolete",),
                ]
        finally:
            assert facet.close_tool_facet(d) == 0


def test_installed_skill_replays_current_mcp_and_withdraws_prompt():
    requests = []
    actions = [
        ("search_skills", {"query": PROMPT}),
        ("manage_plugin", {"name": "skill", "operation": "reload"}),
        ("inject_skill", {"name": PROMPT}),
        ("manage_mcp_server", {"operation": "detach", "name": "demo"}),
        ("read_skill", {"name": PROMPT}),
        ("manage_mcp_server", {"operation": "attach", "name": "demo"}),
        ("read_skill", {"name": PROMPT}),
    ]

    def respond(req):
        n = len(requests)
        requests.append(req)
        if n == len(actions):
            return _text_reply("done", "Checked declarations.")
        alias, args = actions[n]
        return _tool_calls_reply(f"op{n}", [(f"c{n}", "call_tool", {"alias": alias, "arguments": args})])

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as d:
            root = Path(d)
            _server(root)
            with installed_services(root, url, "mcp", "skill", management=True):
                frames = _send_socket_turn(root / "pal.sock", "Check skill declarations.")
                texts = [_message_texts(req) for req in requests]
                assert "Checked declarations." in str(frames), (frames, texts[-1][-2000:])
                assert "MCP prompt: brief" in texts[1], texts[1][-1000:]
                assert '"logical_unload_committed":true' in texts[2], texts[2][-1000:]
                assert "<skill" in texts[3] and "render_mcp_demo_brief" in texts[3]
                assert "skill_not_found" in texts[5] and "skill_not_found" not in texts[4], texts[5][-1400:]
                assert "MCP prompt: brief" in texts[7][len(texts[6]):], texts[7][-1400:]
                assert "peer-rendered-brief" not in texts[-1]
                assert all(req["tools"] == requests[0]["tools"] for req in requests)
    finally:
        server.shutdown()
        server.server_close()


def test_declared_edit_requires_delivery_and_is_bound_to_its_producer(tmp_path):
    root = str(tmp_path)
    PluginSettings(tmp_path).set("plugin.enabled:skill", True)
    (tmp_path / "config").mkdir(exist_ok=True)
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [SKILL, BROWSER]}))
    candidates = (("skill", "1.0.0", True, (), True), ("web_fetch", "0.2.0"))

    def title(generation=1):
        result = _invoke(root, generation, "read_skill", {"name": "pal.self.maintenance"})
        assert result[1], result
        return json.loads(result[4])["skill"]["title"]

    def change(label):
        result = _invoke(root, 1, "update_skill", {"name": "pal.self.maintenance", "patch": {"title": label}})
        assert result[1] and result[11], result
        return result[11]

    assert facet.open_installed_tool_facet(root, "", candidates) == 0
    try:
        first, second = change("Edited"), change("Conflicting")
        original = title()
        assert original != "Edited"
        assert fixture_calls.settle_tool_delivery_facet(root, first, 1) == 0
        assert fixture_calls.settle_tool_delivery_facet(root, first, 3) == 0
        assert fixture_calls.settle_tool_delivery_facet(root, second, 1) == 1
        assert fixture_calls.settle_tool_delivery_facet(root, second, 2) == 0
        assert title() == "Edited"
        assert json.loads(fixture_calls.stage_tool_generation(root, 1, 2, BROWSER, False))["ok"]
        assert title(2) == "Edited"
    finally:
        assert facet.close_tool_facet(root) == 0
    assert facet.open_installed_tool_facet(root, "", candidates) == 0
    try:
        assert title() == original
    finally:
        assert facet.close_tool_facet(root) == 0


def test_foreign_declaration_rolls_back_provider_and_manager(monkeypatch):
    from pal.mcp.ipc import McpManagerClient
    from pal.plugins_builtin.mcp import native_tools as mcp

    with TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        _server(root)
        PluginSettings(root).set("plugin.enabled:skill", True)
        (root / "config").mkdir(exist_ok=True)
        (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": [SKILL, mcp.__name__]}))
        candidates = (("skill", "1.0.0", True, (), True), ("mcp", "0.1.0"))
        client = McpManagerClient(root)
        publish = mcp.publish_declarations
        with monkeypatch.context() as patch:
            patch.setattr(mcp, "publish_declarations", lambda skills: publish(
                replace(skill, module_id="skill") for skill in skills
            ))
            assert facet.open_installed_tool_facet(d, "", candidates) == 1
        assert not client.socket_path.exists() and not client.port_path.exists()
        assert facet.open_installed_tool_facet(d, "", candidates) == 0
        try:
            assert _invoke(d, 1, "read_skill", {"name": PROMPT})[1]
        finally:
            assert facet.close_tool_facet(d) == 0


def test_installed_declarations_against_legacy_projection():
    import os
    import subprocess
    import sys

    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy:
        pytest.skip("requires the independent Python baseline")
    script = """
import json, sys
from pathlib import Path
sys.path[:0] = [str(Path(sys.argv[1]) / 'src'), sys.argv[1]]
from pal.core.module_registry import ModuleHandle
from pal.foundation import PalV2Database
from pal.lsp.plugin import LspManagerPluginProvider
from pal.mcp.model import McpDiscoverySnapshot, McpPromptSpec
from pal.mcp.plugin import McpManagerPluginProvider
from pal.skill import service
from pal.skill.capabilities import SkillIntrospectionProvider
from pal.skill.models import SkillModel
from pal.skill.publication import DeclaredSkillProjection
from pal.skill.tools import skill_read_dict
from pal.web_fetch.capabilities import WebFetchIntrospectionProvider
assert Path(service.__file__).is_relative_to(sys.argv[1])
db = PalV2Database(Path('legacy.sqlite3'))
db.initialize([SkillModel])
try:
    runtime = service.SkillService()
    observer = DeclaredSkillProjection(runtime)
    mcp = McpManagerPluginProvider(Path.cwd(), None)
    snapshot = McpDiscoverySnapshot(server_id='demo', transport='stdio', prompts=(McpPromptSpec(name='brief'),))
    mcp.projection = mcp.compiler.compile(module_id='mcp', snapshots=(snapshot,), invoker=None)
    for name, provider in [('skill', SkillIntrospectionProvider(runtime)), ('lsp', LspManagerPluginProvider(Path.cwd())),
                           ('mcp', mcp), ('web_fetch', WebFetchIntrospectionProvider(None))]:
        observer.published(ModuleHandle(name, 'detachable', introspection_provider=provider))
    print(json.dumps({s.skill_id: skill_read_dict(s, include_manual=True) for s in runtime.repository.list_skills()}))
finally:
    db.close()
"""
    with TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        baseline = json.loads(subprocess.check_output(
            [sys.executable, "-I", "-c", script, str(Path(legacy).resolve())], cwd=root, text=True,
        ))
        _server(root)
        candidates = (("skill", "1.0.0", True, (), True), ("web_fetch", "0.2.0"), ("lsp", "0.1.0"), ("mcp", "0.1.0"))
        for name, *_ in candidates:
            PluginSettings(root).set(f"plugin.enabled:{name}", True)
        (root / "config").mkdir(exist_ok=True)
        (root / "config/native_tool_providers.json").write_text(json.dumps({
            "modules": [f"pal.plugins_builtin.{name}.native_tools" for name, *_ in candidates],
        }))
        assert facet.open_installed_tool_facet(d, "", candidates) == 0
        try:
            state = _invoke(d, 1, "inspect_skill_state", {})
            assert json.loads(state[4])["skill_count"] == len(baseline) == 7
            from pal.skill.builtin_skills import (
                PAL_SELF_MAINTENANCE_MANUAL, PAL_PLUGIN_DEVELOPMENT_MANUAL, PAL_CHANNEL_PROVIDER_DEVELOPMENT_MANUAL,
            )
            # Only the three version-specific handbooks differ from the legacy content.
            native_manuals = {
                "pal.self.maintenance": PAL_SELF_MAINTENANCE_MANUAL,
                "pal.plugin.development": PAL_PLUGIN_DEVELOPMENT_MANUAL,
                "pal.channel.provider.development": PAL_CHANNEL_PROVIDER_DEVELOPMENT_MANUAL,
            }
            assert native_manuals.keys() <= baseline.keys()
            for name, expected in baseline.items():
                result = _invoke(d, 1, "read_skill", {"name": name, "include_manual": True})
                assert result[1], name
                actual = json.loads(result[4])["skill"]
                assert actual.pop("updated_at") and expected.pop("updated_at")
                expected["manual_text"] = native_manuals.get(
                    name, expected["manual_text"].replace("`read_tool`", "`man_tool`"),
                )
                if name == "pal.web.browser":
                    # Private browser files are now published as host snapshot IDs.
                    before = "Read beyond the preview using rg/read_file on text_file.file_path."
                    assert before in expected["manual_text"]
                    expected["manual_text"] = expected["manual_text"].replace(
                        before, "Read beyond the preview with read_result_snapshot using text_file.snapshot_id.\n"
                        "   If the CLI returned a file_path instead, read that file.",
                    )
                if name == "pal.channel.provider.development":
                    # The native layout moved the channel guide with the Python package.
                    assert expected["source_refs"] == ["pal.skill.builtin_skills", "src/pal/channel/README.md"]
                    guide = "python/pal/channel/README.md"
                    assert (Path(__file__).resolve().parents[1] / guide).is_file()
                    expected["source_refs"] = ["pal.skill.builtin_skills", guide]
                if name == "pal.lsp.template.development":
                    assert expected["source_refs"][1] == "src/pal/lsp/config.py"
                    expected["source_refs"][1] = "python/pal/lsp/config.py"
                    expected["manual_text"] = expected["manual_text"].replace(
                        "`src/pal/lsp/server_templates/`", "`python/pal/lsp/server_templates/`",
                    )
                assert actual == expected, name
        finally:
            assert facet.close_tool_facet(d) == 0


def test_native_maintenance_manual_and_provider_example(tmp_path, monkeypatch):
    from pal.skill.builtin_skills import PAL_PLUGIN_DEVELOPMENT_MANUAL

    example = PAL_PLUGIN_DEVELOPMENT_MANUAL.split("Example `demo_native.py`:", 1)[1]
    (tmp_path / "demo_native.py").write_text(example.split("```python\n", 1)[1].split("```", 1)[0])
    monkeypatch.syspath_prepend(str(tmp_path))
    root = str(tmp_path)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [SKILL, "demo_native"]}))
    PluginSettings(tmp_path).set("plugin.enabled:skill", True)
    assert facet.open_installed_tool_facet(root, "", (("skill", "1.0.0", True, (), True),)) == 0
    try:
        for name, marker in (
            ("pal.self.maintenance", "Keep the resident running"),
            ("pal.plugin.development", "register_native_tools"),
            ("pal.channel.provider.development", "native_registration()"),
        ):
            reply = _invoke(root, 1, "inject_skill", {"name": name})
            assert reply[1] and marker in reply[12][0][0]
            if name == "pal.self.maintenance":
                for term in ("native_model.common_strategy", "native_model.replay_contract",
                             "/refresh_llm_endpoint", "bind_local_file_tools", "PAL_TEST_SHELL_NATIVE",
                             "next_tool_hints", "first retained success", "read_result_snapshot",
                             "tool_echo_refused", "run_shell"):
                    assert term in reply[12][0][0]
            if name == "pal.plugin.development":
                assert "missing_failure_guidance" in reply[12][0][0]
                assert "echo_tag" in reply[12][0][0]
            if name == "pal.channel.provider.development":
                assert "BaseToolRenderer" in reply[12][0][0]
                assert "super().render_tool(echo)" in reply[12][0][0]
        tools = {item["alias"]: item for item in json.loads(facet.describe_tool_facet(root))["tools"]}
        assert tools["demo_status"]["next_tool_hints"] == [{
            "name": "demo_details", "use_when": "Check the version of a ready demo.",
        }]
        reply = _invoke(root, 1, "demo_status", {})
        assert reply[1] and reply[3] == "Demo is ready."
        rejected = _invoke(root, 1, "demo_details", {"section": "unknown"})
        assert not rejected[1] and rejected[13] == ("rejected", "not_started", "correct_input")
        assert json.loads(rejected[6][0])["recovery"] == "Set section to version and try again."
        corrected = _invoke(root, 1, "demo_details", {"section": "version"})
        assert corrected[1] and corrected[3] == "Demo version 1."
    finally:
        assert facet.close_tool_facet(root) == 0


def test_maintenance_skill_reload_reads_edited_installed_manual():
    requests = []
    actions = [
        ("inject_skill", {"name": "pal.self.maintenance"}),
        ("manage_plugin", {"name": "skill", "operation": "reload"}),
        ("inject_skill", {"name": "pal.self.maintenance"}),
    ]
    marker = "Disposable maintenance revision"

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index == 1:
            text = source.read_text()
            source.write_text(text.replace("## Native resident maintenance", "## " + marker, 1))
        if index >= len(actions):
            return _text_reply("done", "Maintenance checked.")
        alias, args = actions[index]
        return _tool_calls_reply(f"op{index}", [(f"c{index}", "call_tool", {"alias": alias, "arguments": args})])

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as d:
            root = Path(d)
            source = root / "fixture-site/pal/skill/builtin_skills.py"
            with installed_services(root, url, "skill", management=True, package_fixture=lambda _: None) as proc:
                frames = _send_socket_turn(root / "pal.sock", "Check the maintenance guide.")
                assert proc.poll() is None
                assert "Maintenance checked." in str(frames)
                texts = [_message_texts(req) for req in requests]
                assert "## Native resident maintenance" in texts[1] and marker not in texts[1]
                assert '"logical_unload_committed":true' in texts[2]
                assert marker in texts[3]
                assert all(req["tools"] == requests[0]["tools"] for req in requests)
    finally:
        server.shutdown()
        server.server_close()
