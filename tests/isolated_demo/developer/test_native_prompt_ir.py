"""Canonical cross-language IR value contract; no provider or runtime state."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess

import pytest
from pal.llm.ir import (
    LLMMessageIR, LLMRequestIR, LLMResponseIR, LLMUsageIR, LLMFinishReason,
    MessageRole, MessageState, PromptRegionIR, InstructionScopeIR,
    GenerationPolicyIR, ThinkingLevel, TextPartIR, ImagePartIR, ReasoningPartIR,
    ArtifactRefPartIR, ReplayEnvelope, WireShape,
)
from pal.llm.serde import (message_from_payload, message_to_payload, request_to_payload, response_to_payload,
                           semantic_message_to_payload, semantic_request_envelope)
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR, ToolDefinitionIR, EffectOutcome
from pal.shared.result_snapshot import ResultSnapshotRef


@pytest.fixture
def driver():
    value = os.environ.get("PAL_NATIVE_IR_DRIVER")
    if not value:
        pytest.skip("typed IR driver not built")
    return Path(value)


def run(driver, mode, value, *, valid=True, raw=False):
    payload = value if raw else json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    result = subprocess.run([str(driver), mode], input=payload, capture_output=True, text=True, timeout=10)
    if not valid:
        assert result.returncode == 1, (result.stdout, result.stderr)
        return None
    assert result.returncode == 0, (result.stdout, result.stderr)
    return json.loads(result.stdout)


def messages():
    return (
        LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("rules"),), message_id="system", prompt_region=PromptRegionIR.STABLE_SYSTEM),
        LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("one turn"),), message_id="scope", instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE),
        LLMMessageIR(MessageRole.USER, (TextPartIR("你好"), ImagePartIR("data:image/png;base64,dummy", "image/png")), message_id="user", metadata={"order": {"z": 2, "a": [1, True, None]}}),
        LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("thought", True), ToolCallIR("call", "read", {"x": 1, "y": "value"})), message_id="assistant",
            state=MessageState.COMPLETE, replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE,"endpoint","model",{"item": {"id": "one"}}, {"source": True})),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR("call", "read", "result", False, "failed", structured={"a": [1]}, context_delivery={"notice": True},
            snapshot_refs=(ResultSnapshotRef("snap","relative/path","digest",123,"call","full"),), replay_result_ref="replay", effect=EffectOutcome.UNKNOWN),), message_id="tool"),
    )


def test_canonical_messages_all_part_types(driver):
    source = [message_to_payload(m) for m in (*messages(), LLMMessageIR(MessageRole.USER,
        (ArtifactRefPartIR("artifact", "document", "f", "summary", "available", ("view",)),), message_id="artifact"))]
    assert run(driver, "messages", source) == source
    response = run(driver, "messages", source)
    assert list(response[2]["metadata"]["order"]) == ["z", "a"]
    # A native replay identity is open to a new external shape module.
    source[3]["replay"]["wire_shape"] = "new_external_shape"
    assert run(driver, "messages", source) == source


def test_canonical_request_and_response(driver):
    req = LLMRequestIR(messages(), (ToolDefinitionIR("read", "read text", {"type": "object", "properties": {"x": {"type": "string"}}}),),
        GenerationPolicyIR(400, 0.3, ThinkingLevel.HIGH, 100, reasoning_context="all_turns"),
        model_hint="model", logical_scope_id="scope", metadata={"key": "value"}, request_instructions="temporary")
    payload = request_to_payload(req)
    assert run(driver, "request", payload) == payload
    assert run(driver, "semantic_request", payload) == {**payload, "metadata": {}}
    run(driver, "semantic_request", {**payload, "metadata": []}, valid=False)
    reply = LLMResponseIR(messages()[3], LLMFinishReason.TOOL_CALLS,
        LLMUsageIR(input_tokens=100, output_tokens=3, raw_counters=(("negative", -1), ("cost", 0.2)),
            reported_fields=("input_tokens",), raw_input_tokens=110, final=True), provider_generation_id="reply", attempt_ids=("attempt",))
    payload = json.loads(json.dumps(response_to_payload(reply)))
    assert run(driver, "response", payload) == payload


def test_provider_diagnostics_are_preserved_in_owner_records_not_model_messages(driver):
    record = message_to_payload(messages()[3])
    diagnostics = {"container": {"id": "fixture"}, "unknown_activity_count": 2}
    record["metadata"]["provider_response_metadata"] = diagnostics
    imported = message_from_payload(record)
    assert imported.provider_diagnostics == diagnostics
    assert "provider_response_metadata" not in imported.metadata
    assert message_to_payload(imported) == record
    assert run(driver, "messages", [record]) == [record]
    semantic = semantic_message_to_payload(imported)
    assert semantic["metadata"] == {}
    request = LLMRequestIR((imported,), (), GenerationPolicyIR(128))
    legacy = request_to_payload(request)
    assert run(driver, "request", legacy) == legacy
    assert run(driver, "semantic_request", legacy) == semantic_request_envelope(request, request.messages, request.tools)
    malformed = {**record, "metadata": {"provider_response_metadata": []}}
    run(driver, "messages", [malformed], valid=False)
    with pytest.raises(ValueError, match="invalid provider diagnostic"):
        message_from_payload(malformed)


def test_legacy_effort_record_has_one_typed_semantic_event(driver):
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("follow-up"),), message_id="effort")
    marker = {"endpoint_id": "model-route", "model_id": "model", "wire_shape": "openai_response",
              "route_origin": "binding", "effort": "high"}
    annotated = {**marker, "legacy_annotation": {"owner": "not strategy"}}
    record = message_to_payload(user)
    record["metadata"] = {"pal_effort_update": annotated}
    req = request_to_payload(LLMRequestIR((user,), (), GenerationPolicyIR(128)))
    req["messages"] = [record]
    assert run(driver, "request", req) == req
    semantic = run(driver, "semantic_request", req)
    assert semantic["messages"][0]["metadata"] == {"pal_effort_update": marker}
    # A malformed legacy control remains inspectable as an owner record;
    # it does not become a fabricated valid update or disappear altogether.
    record["metadata"]["pal_effort_update"] = {"effort": "high"}
    assert run(driver, "request", req) == req
    assert run(driver, "semantic_request", req)["messages"][0]["metadata"] == {"pal_effort_update": {}}
    # A legacy pin carries route evidence without authorizing an update.
    route_only = {k: v for k, v in marker.items() if k != "effort"}
    record["metadata"]["pal_effort_update"] = {**route_only, "base": "low", "effective": "high"}
    assert run(driver, "request", req) == req
    assert run(driver, "semantic_request", req)["messages"][0]["metadata"] == {"pal_effort_update": route_only}


@pytest.mark.parametrize("old,semantic", [(0, {"continuity_part_index": 0}),
    (False, {"continuity_part_index": 0}), (0.0, {"continuity_part_index": 0}), (3, {})])
def test_legacy_cache_boundary_is_typed_or_owner_only(driver, old, semantic):
    assistant = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("summary"),), message_id="continuity")
    record = message_to_payload(assistant)
    record["metadata"] = {"continuity_part_index": old}
    request = request_to_payload(LLMRequestIR((assistant,), (), GenerationPolicyIR(128)))
    request["messages"] = [record]
    assert run(driver, "request", request) == request
    assert run(driver, "semantic_request", request)["messages"][0]["metadata"] == semantic


@pytest.mark.parametrize("origin,timestamp", [
    ("user", "2026-12-06T09:00:00+00:00"), ("", ""), (None, False), ({"old": True}, [1, 2]),
])
def test_conversation_annotations_are_durable_owner_data(driver, origin, timestamp):
    msg = LLMMessageIR(MessageRole.USER, (TextPartIR("正文 🌚"),), message_id="conversation")
    payload = request_to_payload(LLMRequestIR((msg,), (), GenerationPolicyIR(128)))
    record = payload["messages"][0]
    record["metadata"] = {"conversation_origin": origin, "conversation_timestamp": timestamp}
    assert run(driver, "request", payload) == payload
    assert run(driver, "messages", [record]) == [record]
    semantic = run(driver, "semantic_request", payload)
    assert semantic["messages"][0] == {**record, "metadata": {}}


@pytest.mark.parametrize("sources", [
    [{"message_id": "source-1", "metadata": {"conversation_timestamp": "old"}, "conversation_text": "中文"},
     {"message_id": "source-2", "metadata": {}}],
    [], None, ["old record"], [{"metadata": {}, "message_id": "reordered", "extra": True}],
])
def test_interjection_sources_are_durable_owner_records(driver, sources):
    msg = LLMMessageIR(MessageRole.USER, (TextPartIR("combined"),), message_id="batch")
    payload = request_to_payload(LLMRequestIR((msg,), (), GenerationPolicyIR(128)))
    record = payload["messages"][0]
    record["metadata"] = {"interjection_sources": sources}
    assert run(driver, "messages", [record]) == [record]
    assert run(driver, "request", payload) == payload
    assert run(driver, "semantic_request", payload)["messages"][0] == {**record, "metadata": {}}


@pytest.mark.parametrize("fields", [
    {"continuity_id": "seed", "from_user_id": 42, "source_metadata": {"origin": "中文"}, "control_payload": {"historical": True}},
    {"continuity_id": None, "from_user_id": None, "source_metadata": [], "control_payload": False},
    {"continuity_id": {"old": True}, "from_user_id": "legacy", "source_metadata": None},
])
def test_legacy_channel_and_continuity_annotations_do_not_enter_semantic_ir(driver, fields):
    msg = LLMMessageIR(MessageRole.USER, (TextPartIR("ordinary text"),), message_id="record")
    payload = request_to_payload(LLMRequestIR((msg,), (), GenerationPolicyIR(128)))
    record = payload["messages"][0]
    record["metadata"] = fields
    assert run(driver, "messages", [record]) == [record]
    assert run(driver, "request", payload) == payload
    assert run(driver, "semantic_request", payload)["messages"][0] == {**record, "metadata": {}}


@pytest.mark.parametrize("archive", [
    {"compact_op_id": "op", "ranges": [{"path": "opaque", "record_count": 3}], "future": {"opaque": True}},
    {"compact_op_id": None}, {"compact_op_id": False}, {"compact_op_id": []}, {}, None, ["legacy"],
])
@pytest.mark.parametrize("native_window", [False, True])
def test_summary_archive_reference_is_a_durable_owner_record(driver, archive, native_window):
    replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "ep", "model",
                            {"output": [{"type": "compaction", "encrypted_content": "opaque"}], "_pal_compaction": {"version": 1}}) if native_window else None
    msg = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("summary"),), message_id="summary",
                       semantic_kind="runtime_context_summary", replay=replay)
    payload = request_to_payload(LLMRequestIR((msg,), (), GenerationPolicyIR(128)))
    metadata = {} if native_window else {"schema": "pal.compaction.continuity.v1", "kind": "pal"}
    payload["messages"][0]["metadata"] = metadata
    semantic = run(driver, "semantic_request", payload)
    record = {**payload["messages"][0], "metadata": {**metadata, "conversation_history": archive}}
    payload["messages"][0] = record
    assert run(driver, "messages", [record]) == [record]
    assert run(driver, "request", payload) == payload
    assert run(driver, "semantic_request", payload) == semantic
    # No new local-data privilege is granted to arbitrary message roles or
    # an unclassified summary.
    unclassified = {**record, "semantic_kind": "ordinary", "metadata": {"conversation_history": archive}}
    payload["messages"][0] = unclassified
    assert run(driver, "messages", [unclassified]) == [unclassified]
    assert run(driver, "semantic_request", payload)["messages"][0]["metadata"] == unclassified["metadata"]


@pytest.mark.parametrize("kind", ["pal", "bunshin"])
@pytest.mark.parametrize("document", [
    {}, {"summary": "摘要", "continuity": {"z": 1, "a": [2**64 - 1, False]}},
    {"summary": None, "continuity": None, "memory_candidates": None, "compaction_diagnostics": None},
    {"summary": ["old form"], "memory_candidates": [{"title": "example", "note": "文"}],
     "compaction_diagnostics": ["old diagnostic"]},
])
def test_recognized_text_summary_document_is_physically_detached(driver, kind, document):
    msg = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("rendered summary"),), message_id="summary",
                       semantic_kind="runtime_context_summary")
    base = message_to_payload(msg)
    metadata = {"schema": "pal.compaction.continuity.v1", "kind": kind, **document}
    record = {**base, "metadata": metadata}
    assert run(driver, "text_summary_owner", [record]) == [{"metadata": {}, "record": {"kind": kind, "document": document}}]
    assert run(driver, "messages", [record]) == [record]
    request = request_to_payload(LLMRequestIR((msg,), (), GenerationPolicyIR(128)))
    expected = run(driver, "semantic_request", request)
    request["messages"][0] = record
    assert run(driver, "request", request) == request
    assert run(driver, "semantic_request", request) == expected
    # A real unknown provider feature is not reclassified as a summary field.
    unknown = {**record, "metadata": {**metadata, "future_policy": {"value": True}}}
    assert run(driver, "text_summary_owner", [unknown])[0]["metadata"] == {"future_policy": {"value": True}}
    assert run(driver, "messages", [unknown]) == [unknown]


def test_unclassified_summary_document_remains_unmodified(driver):
    msg = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("body"),), message_id="summary",
                       semantic_kind="runtime_context_summary")
    base = message_to_payload(msg)
    fields = {"schema": "pal.compaction.continuity.v1", "kind": "pal", "summary": "old", "compaction_diagnostics": []}
    for record in (
        {**base, "metadata": {**fields, "kind": "future"}},
        {**base, "metadata": {**fields, "schema": "other"}},
        {**base, "metadata": {"summary": "no schema", "compaction_diagnostics": []}},
        {**base, "role": "user", "metadata": fields},
        {**base, "semantic_kind": "ordinary", "metadata": fields},
    ):
        assert run(driver, "text_summary_owner", [record]) == [{"metadata": record["metadata"], "record": None}]
        assert run(driver, "messages", [record]) == [record]


@pytest.mark.parametrize("kind,owned", [
    ("runtime_context_skill", {"skill_id", "title", "source_provider", "source_section", "source_title"}),
    ("pal_prompt_context", {"source_provider", "source_section", "source_title"}),
    ("reference", {"source_provider", "source_section", "source_title"}),
    ("ordinary", set()),
])
@pytest.mark.parametrize("metadata", [
    {"skill_id": "example", "title": "例", "source_provider": "module", "source_section": "scope", "source_title": ""},
    {"skill_id": None, "title": ["legacy"], "source_provider": {"old": 2**64 - 1}, "source_section": False, "source_title": 0},
    {"skill_id": "example", "unknown_record": {"value": True}},
])
def test_prompt_provenance_detached_losslessly(driver, kind, owned, metadata):
    msg = LLMMessageIR(MessageRole.USER, (TextPartIR("same text"),), message_id="prompt", semantic_kind=kind)
    base = message_to_payload(msg)
    record = {**base, "metadata": metadata}
    result = run(driver, "prompt_provenance_owner", [record])
    assert result == [{"metadata": {k: v for k, v in metadata.items() if k not in owned},
                       "record": {k: v for k, v in metadata.items() if k in owned}}]
    assert run(driver, "messages", [record]) == [record]
    request = request_to_payload(LLMRequestIR((msg,), (), GenerationPolicyIR(128)))
    # Unclassified legacy metadata remains in the explicit semantic-record
    # envelope; the trusted model projection is separately tested.
    request["messages"][0]["metadata"] = {k: v for k, v in metadata.items() if k not in owned}
    expected = run(driver, "semantic_request", request)
    request["messages"][0] = record
    assert run(driver, "request", request) == request
    assert run(driver, "semantic_request", request) == expected


@pytest.mark.parametrize("metadata", [
    {"pal_authored": True, "scope_turn_id": "", "context_key": "fixture",
     "context_kind": "note", "history_fact": "checklist",
     "source_tool_call_id": "old-call", "source_tool_name": "old-source"},
    {"pal_authored": "legacy", "scope_turn_id": None, "context_key": ["old"],
     "context_kind": False, "history_fact": True,
     "source_tool_call_id": 42, "source_tool_name": {"legacy": True}},
    {"pal_authored": False, "scope_turn_id": "turn"},
])
def test_context_identity_owner_roundtrip(driver, metadata):
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("ordinary text"),), message_id="user")
    record = message_to_payload(user)
    request = request_to_payload(LLMRequestIR((user,), (), GenerationPolicyIR(128)))
    expected = run(driver, "semantic_request", request)
    record["metadata"] = metadata
    request["messages"] = [record]
    assert run(driver, "messages", [record]) == [record]
    assert run(driver, "request", request) == request
    assert run(driver, "semantic_request", request) == expected


@pytest.mark.parametrize("details", [
    {"source_revision": 2**64 - 1, "withdrawn": False, "context_title": "标题",
     "context_action": "replace", "event_id": "", "replaces_revision": 1,
     "checklist_active": True, "remaining": ["一", "二"], "remaining_count": 2},
    {"source_revision": -1, "withdrawn": "legacy", "context_title": None,
     "context_action": ["old"], "event_id": 3, "replaces_revision": True,
     "checklist_active": [1], "remaining": ["one", 2], "remaining_count": 1.0},
    {"checklist_active": False, "remaining": []},
])
def test_prompt_context_detail_owner_roundtrip(driver, details):
    context = LLMMessageIR(MessageRole.USER, (TextPartIR("context"),),
                           message_id="fact", semantic_kind="pal_prompt_context")
    request = request_to_payload(LLMRequestIR((context,), (), GenerationPolicyIR(128)))
    expected = run(driver, "semantic_request", request)
    record = request["messages"][0]
    record["metadata"] = {"pal_authored": True, "history_fact": "checklist", **details}
    assert run(driver, "messages", [record]) == [record]
    assert run(driver, "request", request) == request
    assert run(driver, "semantic_request", request) == expected
    # Generic extension payloads with coincidentally named keys are not
    # reinterpreted as Prompt's private typed details.
    record["semantic_kind"] = "ordinary"
    record["metadata"] = details
    assert run(driver, "messages", [record]) == [record]
    assert run(driver, "semantic_request", request)["messages"][0]["metadata"] == details


def test_native_boundary_rejects_invalid_authority_and_numeric_loss(driver):
    source = message_to_payload(messages()[3]); source["role"] = "user"
    run(driver, "messages", [source], valid=False)
    source = message_to_payload(messages()[2]); source["unknown_future_field"] = True
    run(driver, "messages", [source], valid=False)
    source = message_to_payload(messages()[2]); source["metadata"] = {"oversized": 2**100}
    run(driver, "messages", [source], valid=False)
    source["metadata"] = {"allowed": 2**64-1}
    assert run(driver, "messages", [source]) == [source]
    run(driver, "messages", '[{"role":"user","role":"assistant"}]', raw=True, valid=False)
    req = request_to_payload(LLMRequestIR(messages(), (), GenerationPolicyIR(10)))
    req["messages"].append(message_to_payload(LLMMessageIR(MessageRole.USER,(ArtifactRefPartIR("a"),),message_id="a")))
    run(driver,"request",req,valid=False)


def test_frozen_left_chain_preserves_canonical_request(driver):
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("left user"),), message_id="u")
    call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "read", {"x": 1}),), message_id="c")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "read", "result"),), message_id="r")
    right = LLMMessageIR(MessageRole.USER, (TextPartIR("right user"),), message_id="right")
    payload = request_to_payload(LLMRequestIR((user, call, result, right), (), GenerationPolicyIR(32)))
    assert run(driver, "frozen_request", {"request": payload, "segments": [1, 2]}) == payload
    # A promotion cannot cut through an unclosed tool group.
    run(driver, "frozen_request", {"request": payload, "segments": [2]}, valid=False)


@pytest.mark.parametrize(("raw", "kind"), [
    ("", "syntax"),
    ("{", "syntax"),
    ("{} {}", "syntax"),
    ('"\\ud800"', "syntax"),
    ('{"a": 1, "a": 2}', "schema"),
    (str(2**64), "schema"),
    (str(-(2**63)-1), "schema"),
    ("1e10000", "syntax"),
    ("[" * 129 + "0" + "]" * 129, "limit"),
    (b'"\xff"', "syntax"),
    (b"{}\0junk", "syntax"),
    (b"{}\0", "syntax"),
    (b"1\0junk", "syntax"),
])
def test_parse_error_is_a_typed_failure(driver, raw, kind):
    data = raw if isinstance(raw, bytes) else raw.encode()
    result = subprocess.run([str(driver), "parse"], input=data, capture_output=True, timeout=10)
    assert result.returncode == 1 and not result.stdout, (result.returncode, result.stdout, result.stderr)
    assert result.stderr.startswith(f"{kind}: ".encode()), result.stderr


def test_parser_boundary_exact_values(driver):
    for raw, expected in [
        (str(2**64-1), 2**64-1),
        (str(-(2**63)), -(2**63)),
        ("0.25", .25),
        ('{"z": 1, "a": "中文"}', {"z": 1, "a": "中文"}),
        ("null", None),
        ('"\\u0000"', "\0"),
    ]:
        assert run(driver, "parse", raw, raw=True) == expected


@pytest.mark.parametrize("mode", ["invalid_native_enum", "invalid_native_counter"])
def test_typed_native_values_cannot_encode_invalid_state(driver, mode):
    result = subprocess.run([str(driver), mode], input="null", text=True, capture_output=True, timeout=10)
    assert result.returncode == 1 and not result.stdout
    assert result.stderr.startswith("schema: "), result.stderr


@pytest.mark.parametrize("field,value", [
    ("role", 17), ("message_id", "  "), ("parts", {}), ("parts", [{"kind": "unknown"}]),
    ("parts", [{"text": "no tag"}]), ("replay", {"wire_shape": "shape"}), ("metadata", []),
    ("instruction_scope", "invalid"), ("state", "unknown"),
])
def test_malformed_semantic_fields_are_not_process_aborts(driver, field, value):
    source = message_to_payload(messages()[2])
    source[field] = value
    result = subprocess.run([str(driver), "messages"], input=json.dumps([source]), text=True, capture_output=True, timeout=10)
    assert result.returncode == 1 and not result.stdout
    assert result.stderr.startswith("schema: "), result.stderr


def test_parser_node_limit(driver):
    # Array itself + 2 million scalar nodes crosses the explicit limit.
    raw = b"[" + b"0," * 1_999_999 + b"0]"
    result = subprocess.run([str(driver), "parse"], input=raw, capture_output=True, timeout=15)
    assert result.returncode == 1 and not result.stdout
    assert result.stderr.startswith(b"limit: IR JSON node limit"), result.stderr



def test_direct_native_request_prefix_pins_and_suffix(driver):
    values = tuple(m for m in messages() if not any(isinstance(p, ArtifactRefPartIR) for p in m.parts))
    payload = request_to_payload(LLMRequestIR(values, (), GenerationPolicyIR(32)))
    for boundary in range(len(values) + 1):
        split = dict(payload, messages=payload["messages"][boundary:])
        result = run(driver, "request_prefix", {"prefix": payload["messages"][:boundary], "request": split})
        assert result["request"] == payload
        assert result["reused"] == (boundary == len(values))

    unresolved = LLMMessageIR(MessageRole.USER, (ArtifactRefPartIR("artifact"),), message_id="artifact")
    run(driver, "request_prefix", {"prefix": [message_to_payload(unresolved)],
        "request": dict(payload, messages=[])}, valid=False)


def test_native_composed_range_reuses_owner_and_keeps_region_and_metadata_filter(driver):
    from dataclasses import replace
    messages = tuple(LLMMessageIR(MessageRole.USER, (TextPartIR(key),), message_id=key,
        prompt_region=PromptRegionIR.SETTLED_HISTORY, metadata={"conversation_timestamp": "local"}) for key in "abc")
    portable = [message_to_payload(m) for m in messages]
    mapped = [message_to_payload(replace(m, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC, metadata={})) for m in messages[1:]]
    assert run(driver, "range_composition", portable) == {
        "joined": [*portable, *mapped], "spliced": [mapped[0], portable[0], mapped[1]],
    }
