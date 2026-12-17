"""Native facet carries optional actions without changing the tool's result."""
from __future__ import annotations

import json
import sys
from types import ModuleType

import pytest

from pal.execution import native_tool_facet as facet
from pal.execution.tool_facade import ToolRejectedError
from pal.lsp.plugin import LspManagerPluginProvider
from pal.plugins_builtin.native_tool_support import mount_native_tool_provider
from pal.shared.tool_protocol import ToolAffordance
from tests import native_facet_calls as fixture_calls


def _publish(tmp_path, monkeypatch, mount):
    module = ModuleType("fixture_native_affordances")
    module.PAL_TOOL_FACET_API = 2
    module.register_native_tools = mount
    monkeypatch.setitem(sys.modules, module.__name__, module)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [module.__name__]}))
    assert facet.open_tool_facet(str(tmp_path)) == 0
    return {tool["alias"]: tool for tool in json.loads(facet.describe_tool_facet(str(tmp_path)))["tools"]}


def _invoke(root, desc, args):
    alias = desc["alias"]
    return fixture_calls.invoke_tool_facet(
        str(root), ("t", f"call-{alias}", alias, desc["canonical"], json.dumps(args), desc["mode"], 0, 0, 1),
    )


@pytest.mark.parametrize("status", ["partial", "unavailable", "rejected", "ok"])
def test_lsp_next_action_survives_native_facet(status, tmp_path, monkeypatch):
    def mount(register, root, _policy):
        provider = LspManagerPluginProvider(root, client_only=True)
        payload = {
            "status": status, "workspace_root": str(root), "primary_server": "clangd",
            "primary_probe_ready": status == "ok",
            "servers": [{"server_id": "clangd", "status": "ok" if status == "ok" else "init_failed"}],
        }
        def respond(*_):
            if status == "rejected":
                raise ToolRejectedError("workspace preparation was rejected", affordances=[
                    ToolAffordance(tool="inspect_lsp_status", arguments={"name": "clangd", "workspace_root": str(root)},
                                   reason="Inspect readiness before retrying."),
                ])
            return payload

        monkeypatch.setattr(provider, "_request_or_error", respond)
        return mount_native_tool_provider(
            register, provider, module_id="lsp", lifecycle_scope="detachable", detachable=True,
            actions=("prepare_lsp_workspace", "inspect_lsp_status"),
        )

    tools = _publish(tmp_path, monkeypatch, mount)
    try:
        reply = _invoke(tmp_path, tools["prepare_lsp_workspace"], {"workspace_root": str(tmp_path)})
        assert reply[0]
        assert reply[1] is (status in {"partial", "ok"})
        structured = json.loads(reply[4])
        assert "affordances" not in structured
        if status == "rejected":
            assert reply[13] == ("rejected", "not_started", "correct_input")
            assert structured["error"] == {"code": "rejected", "effect": "not_started", "retry": "correct_input"}
        else:
            assert structured["status"] == status
            assert reply[13][0] == ("failed" if status == "unavailable" else "complete")
        assert "Tool result metadata:" not in reply[3]
        assert reply[10] is None
        if status == "ok":
            assert reply[6] == ""
        else:
            metadata = json.loads(reply[6][0])
            if status == "rejected":
                assert metadata["error"] == "workspace preparation was rejected"
            elif status == "unavailable":
                assert metadata["code"] == "lsp_unavailable"
                assert metadata["error"] == "clangd: init_failed"
            hint, = metadata["affordances"]
            assert hint["tool"] == "call_tool"
            assert hint["arguments"] == {"name": "inspect_lsp_status", "args": {
                "name": "clangd", "workspace_root": str(tmp_path),
            }}
    finally:
        assert facet.close_tool_facet(str(tmp_path)) == 0


def test_native_facet_filters_before_capping_and_never_executes_suggestions(tmp_path, monkeypatch):
    def mount(register, _root, _policy):
        def offer(_args, _ctx):
            return facet.FacetToolOutcome(ok=True, content="result", structured={"count": 1},
                affordances=(
                    ToolAffordance(tool="not_mounted", arguments={}, reason="unavailable"),
                    ToolAffordance(tool="target", arguments={"n": "wrong"}, reason="wrong type"),
                    ToolAffordance(tool="target", arguments={"n": 0}, reason="X" * 3000),
                    ToolAffordance(tool="target", arguments={"n": 1}, reason="first"),
                    ToolAffordance(tool="call_tool", arguments={"name": "target", "args": {"n": 1}}, reason="repeat"),
                    ToolAffordance(tool="target", arguments={"n": 2}, reason="second"),
                    ToolAffordance(tool="target", arguments={"n": 3}, reason="third"),
                    ToolAffordance(tool="target", arguments={"n": 4}, reason="beyond cap"),
                ))
        schema = {"type": "object", "properties": {"n": {"type": "integer"}}, "required": ["n"]}
        register(facet.FacetToolDescriptor("offer", "offer", "offer", {}), offer)
        register(facet.FacetToolDescriptor("target", "target", "target", schema, requires_approval=True),
                 lambda *_: pytest.fail("rendering must not invoke the action"))
    tools = _publish(tmp_path, monkeypatch, mount)
    try:
        reply = _invoke(tmp_path, tools["offer"], {})
        assert reply[:3] == (True, True, "ok")
        assert json.loads(reply[4]) == {"count": 1}
        assert reply[3] == "result" and reply[10] is None
        assert json.loads(reply[6][0])["affordances"] == [
            {"tool": "target", "arguments": {"n": n}, "reason": reason}
            for n, reason in [(1, "first"), (2, "second"), (3, "third")]
        ]
    finally:
        assert facet.close_tool_facet(str(tmp_path)) == 0


def test_worker_serializes_guidance_and_diagnostic_as_separate_fields():
    from pal.plugins.native_observer_worker import _serialize_outcome

    action = ToolAffordance(tool="inspect", arguments={"workspace": "/w"}, reason="inspect the known workspace")
    outcome = facet.FacetToolOutcome(False, "bulk body", affordances=(action,),
                                    model_metadata={"code": "transport", "error": "upstream request timed out"})
    packet = _serialize_outcome(outcome, {})
    assert packet["content"] == "bulk body"
    assert packet["affordances"] == [action.model_dump(mode="json")]
    assert packet["model_metadata"] == {"code": "transport", "error": "upstream request timed out"}


def test_model_metadata_carries_partial_edit_facts_and_excludes_private_fields():
    from pal.execution.contracts import CapabilityResult
    from pal.plugins_builtin.native_tool_support import _result_metadata

    failed = [{"edit_index": 2, "error_code": "PARTIAL_READ", "required_line_ranges": [[7, 9]]}]
    result = CapabilityResult("ok", "diff body")
    assert _result_metadata(result, {"patch": "diff body"}, "") == {}
    meta = _result_metadata(result, {"patch": "diff body", "applied_edit_indices": [0], "failed_edits": failed},
                            "Read the failed range; do not repeat the applied edit.")
    assert meta == {"details": {"applied_edit_indices": [0], "failed_edits": failed},
                    "recovery": "Read the failed range; do not repeat the applied edit."}
