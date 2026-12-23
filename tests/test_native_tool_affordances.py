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
        register(facet.FacetToolDescriptor("offer", "offer", "offer", {}, is_parallel_safe=False), offer)
        register(facet.FacetToolDescriptor("target", "target", "target", schema, is_parallel_safe=False, requires_approval=True),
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


@pytest.mark.parametrize("effect,retry,advice", [
    ("not_started", "correct_input", "correct the reported input"),
    ("unknown", "reconcile_first", "actual state"),
    ("applied", "safe", "Do not repeat"),
    ("none", "do_not_retry", "Stop here"),
])
def test_external_failure_contract_checked_after_action_filtering(tmp_path, monkeypatch, caplog, effect, retry, advice):
    from pal.shared.tool_outcomes import EffectOutcome, RetryDirective

    def mount(register, _root, _policy):
        def fail(_args, _ctx):
            return facet.FacetToolOutcome(
                False, "Provider rejected the workspace", provider_id="fixture",
                receipt=facet.FacetReceipt("failed", EffectOutcome(effect), RetryDirective(retry)),
                model_metadata={"code": "workspace", "recovery": "  ", "private": "secret"},
                affordances=(ToolAffordance(tool="detached", reason="Not visible"),
                             ToolAffordance(tool="probe", arguments={"offest": 1}, reason="Bad schema")),
            )
        register(facet.FacetToolDescriptor("probe", "probe", "probe", {"type": "object", "additionalProperties": False}, is_parallel_safe=False), fail)

    tools = _publish(tmp_path, monkeypatch, mount)
    try:
        reply = _invoke(tmp_path, tools["probe"], {})
        assert reply[1] is False and reply[3] == "Provider rejected the workspace"
        assert reply[13] == ("failed", effect, retry)
        meta = json.loads(reply[6][0])
        assert meta["code"] == "workspace" and meta["contract_error"] == "missing_failure_guidance"
        assert advice in meta["recovery"]
        assert "affordances" not in meta and "private" not in meta
        assert "failed without usable recovery guidance" in caplog.text
    finally:
        assert facet.close_tool_facet(str(tmp_path)) == 0


def test_unreceipted_external_failure_is_not_safe_to_replay(tmp_path, monkeypatch):
    def mount(register, _root, _policy):
        register(facet.FacetToolDescriptor("probe", "probe", "probe", {}, is_parallel_safe=False),
                 lambda *_: facet.FacetToolOutcome(False, "No receipt returned"))

    tools = _publish(tmp_path, monkeypatch, mount)
    try:
        reply = _invoke(tmp_path, tools["probe"], {})
        assert reply[13] == ("failed", "unknown", "reconcile_first")
        assert "actual state" in json.loads(reply[6][0])["recovery"]
    finally:
        assert facet.close_tool_facet(str(tmp_path)) == 0


def test_role_keeps_public_failure_and_discards_private_diagnostics():
    from pal.bunshin.candidate_builder import _rejected
    from pal.bunshin.native_tools import _outcome_from_result
    from pal.shared.tool_protocol import new_tool_call

    error = ToolRejectedError("Outstanding work", error_code="checklist_invalid",
                              recovery_hint="Finish the work before updating the checklist.",
                              details={"private": "secret"},
                              affordances=[ToolAffordance(tool="inspect", reason="Inspect work")])
    outcome = _outcome_from_result(_rejected(new_tool_call(name="submit_candidate", args={}), error))
    assert outcome.receipt.as_tuple(False) == ("rejected", "not_started", "correct_input")
    assert outcome.model_metadata == {"code": "checklist_invalid", "recovery": error.recovery_hint}
    assert outcome.affordances[0].tool == "inspect"


@pytest.mark.parametrize("status", ["not_resumable", "triage_requires_resolution"])
def test_workflow_blocker_never_claims_resume_or_recommends_internal_action(status):
    from pal.plugins_builtin.bunshin.native_tools import _submit_operation

    class Manager:
        def request_sync(self, method, params):
            return {"workflow_id": "w", "status": status, "state": "blocked", "next_legal_action": "resolve_triage"}

    failed = _submit_operation(Manager(), "resume_workflow", {"workflow_id": "w"}, "Resume")
    assert failed.status == "error" and failed.structured["resumed"] is False
    assert "resolve_triage" not in failed.llm_text
    assert "read_bunshin_task_status" in failed.recovery_hint
    assert ("resolve_bunshin_triage" in failed.recovery_hint) == (status == "triage_requires_resolution")


def test_missing_shell_session_gives_inline_recovery_to_next_model_request(tmp_path):
    import os

    if os.environ.get("PAL_TEST_SHELL_NATIVE") != "1":
        pytest.skip("requires installed native Shell")
    from tests.isolated_demo.developer.test_native_active_tools import (
        _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    from tests.native_service_fixture import installed_services

    seen = []

    def model(request):
        seen.append(request["messages"])
        if len(seen) == 1:
            return _tool_calls_reply("missing", [("lookup", "call_tool", {
                "alias": "read_shell_session", "arguments": {"session_id": 777777},
            })])
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, shell_execution=True):
            _send_socket_turn(tmp_path / "pal.sock", "exercise")
            assert len(seen) == 2
            body, = [str(m["content"]) for m in seen[1] if m["role"] == "tool"]
            assert "invalid_session" in body, body
            assert body.count("do not replay the command") == 1, body
            text, metadata = body.split("Tool result metadata:")
            assert "do not replay the command" in text and "not_started" in metadata
            assert "missing_failure_guidance" not in body and '"recovery":' not in metadata
    finally:
        server.shutdown()
        server.server_close()


def test_success_hint_declarations_leave_binding_to_execution(tmp_path, monkeypatch):
    def mount(register, _root, _policy):
        def unused(*_):
            pytest.fail("hint compilation must not invoke any tools")

        register(facet.FacetToolDescriptor("starter", "starter", "starter", {}, is_parallel_safe=False, next_tool_hints=(
            ("later", "After reviewing the result"), ("absent", "Not available here"),
        )), unused)
        register(facet.FacetToolDescriptor("later", "later", "later", {
            "type": "object", "properties": {
                "path": {"type": "string", "default": "private-default"},
                "mode": {"type": "string", "enum": ["private-value"]},
            }, "required": ["path"],
        }, is_parallel_safe=False, mode="indirect", requires_approval=True), unused)

    tools = _publish(tmp_path, monkeypatch, mount)
    try:
        assert tools["starter"]["next_tool_hints"] == [
            {"name": "later", "use_when": "After reviewing the result"},
            {"name": "absent", "use_when": "Not available here"},
        ]
        assert tools["starter"]["description"] == "starter"
    finally:
        assert facet.close_tool_facet(str(tmp_path)) == 0


@pytest.mark.parametrize("targets", [("starter",), ("later", "later")])
def test_hint_declarations_reject_self_reference_and_duplicates(targets):
    source = facet.FacetToolDescriptor(
        "starter", "starter", "starter", {}, is_parallel_safe=False,
        next_tool_hints=tuple((alias, "After reviewing the result") for alias in targets),
    )
    with pytest.raises(ValueError, match="invalid next-tool relation"):
        facet.success_hint_declarations(source)


def test_progressive_hint_in_next_model_request(tmp_path):
    from tests.isolated_demo.developer.test_native_active_tools import (
        _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    from tests.native_service_fixture import installed_services

    seen = []

    def model(request):
        seen.append(request["messages"])
        if len(seen) <= 3:
            number = str(len(seen))
            plan = [] if number == "1" else [{"step": "private step " + number, "status": "pending"}]
            return _tool_calls_reply("step" + number, [("write" + number, "upsert_checklist", {"plan": plan})])
        if len(seen) == 4:
            return _tool_calls_reply("finish", [("step-done", "complete_checklist_step", {"step": "private step 3"})])
        return _text_reply("answer", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, "checklist"):
            _send_socket_turn(tmp_path / "pal.sock", "exercise")
            assert len(seen) == 5
            rejected, first, repeat, finished = [m["content"][0]["text"] for m in seen[-1] if m["role"] == "tool"]
            assert "next_tool_hints" not in rejected and "not_started" in rejected
            body, meta = first.split("\n\nTool result metadata: ")
            assert "Checklist upserted" in body
            hints = json.loads(meta)["next_tool_hints"]
            assert hints[0]["name"] == "complete_checklist_step"
            assert hints[0]["signature"] == "complete_checklist_step(step: string)"
            assert hints[0]["use_when"] and "private step" not in meta
            assert hints[1]["signature"] == 'call_tool(name="read_checklist", args={})'
            assert "next_tool_hints" not in repeat
            assert "completed and closed" in finished and "next_tool_hints" not in finished
    finally:
        server.shutdown()
        server.server_close()
