"""Observe the installed resident at each loopback HTTP boundary."""
import json
import sqlite3

import pytest

from tests.isolated_demo.developer.resident_preamble import TEXT
from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn, _start_model_server
from tests.isolated_demo.developer.test_native_dialogue_shape_stream import ROUTES, stream
from tests.native_service_fixture import installed_services


@pytest.mark.parametrize("shape", ROUTES)
def test_resident_preamble(tmp_path, shape):
    requests = []

    def respond(body):
        requests.append(body)
        return b"".join(stream(shape, 1))

    def endpoint(db):
        if shape == "gemini_interactions":
            db.execute("""UPDATE llm_endpoints SET capabilities_blob=json_set(capabilities_blob,'$.continuation_mode','full')""")
        db.execute("UPDATE llm_endpoints SET wire_shape=?, supports_streaming=1, supports_tools=1", (shape,))

    def profile(sidecars):
        with sqlite3.connect(sidecars / "artifact/pal.sqlite3") as conn:
            conn.execute("CREATE TABLE IF NOT EXISTS personal_semantic_profile "
                         "(singleton INTEGER PRIMARY KEY, revision INTEGER, document TEXT, source_message TEXT)")
            conn.execute("INSERT INTO personal_semantic_profile VALUES(1,1,?,?)",
                         ("用户喜欢中文和茶。", "fixture"))

    server, url = _start_model_server(respond)
    try:
        with installed_services(tmp_path, url, "artifact", "skill", "checklist", memory=True, execution=True,
                                endpoint_fixture=endpoint, state_fixture=profile):
            frames = _send_socket_turn(tmp_path / "pal.sock", "Hello")
            assert len(requests) == 1, frames
    finally:
        server.shutdown()
        server.server_close()
    wire = requests[0]
    expected = TEXT.replace('"${conversation_archive_directory}"',
                            json.dumps(str(tmp_path / "data/conversation-history"), ensure_ascii=False))
    system, developer = expected.split("\n\n<persona>")
    developer = "<persona>" + developer
    if shape == "openai_response":
        first, second, user = wire["input"]
        assert [first["role"], second["role"], user["role"]] == ["system", "developer", "user"]
        assert first["content"] == [{"type": "input_text", "text": system}]
        assert second["content"] == [{"type": "input_text", "text": developer}]
    elif shape == "openai_completion":
        first, user = wire["messages"]
        assert first == {"role": "system", "content": expected}
        assert user["role"] == "user"
    elif shape == "anthropic_messages":
        assert [block["text"] for block in wire["system"]] == [system, developer]
        assert [message["role"] for message in wire["messages"]] == ["user"]
    else:
        assert wire["system_instruction"] == expected
        assert [item["type"] for item in wire["input"]] == ["user_input"]
