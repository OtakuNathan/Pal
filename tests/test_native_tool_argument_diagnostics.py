"""Check the error text and receipt returned to the model through call_tool."""
from tests.native_service_fixture import installed_services
from tests.test_native_channel_management import _providers
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401


def _check(invoke, cases):
    for alias, arguments, detail in cases:
        reply = invoke(alias, full_receipt=True, **arguments)
        assert detail in reply, (alias, reply)
        assert "did not start" in reply, (alias, reply)
        assert "correct" in reply.lower() or "Supply only batch_id" in reply, (alias, reply)
        if alias == "commit_memory_candidates":
            assert "[invalid_arguments]" in reply and "Supply only batch_id" in reply, reply
        assert "fixture-secret" not in reply, alias


def test_channel_and_package_argument_diagnostics(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def configure(root, conn):
        _providers(root, conn)
        source = root / "channel/providers/fixture-provider/native_physical.py"
        source.write_text(source.read_text().replace(
            '("fixture_provider",), Provider)', '("fixture_provider",), Provider, auth_fields=("token",))',
        ))

    auth = "set_channel_endpoint_auth_material"
    with installed_services(root, url, "checklist", management=True, channel_fixture=configure):
        _check(invoke, [
            ("send_channel_message", {"name": "first"}, "message is required"),
            ("send_channel_message", {"name": "first", "message": 1}, "message must be a string"),
            ("send_channel_message", {"name": "first", "message": "/status"}, "not a slash command"),
            ("send_channel_attachment", {"path": "x", "caption": 1}, "caption must be a string"),
            ("manage_channel_endpoint", {"name": "first", "operation": "bad"}, "operation must be"),
            ("inspect_channel_endpoint", {"name": "first", "typo": True}, "unexpected argument"),
            (auth, {"name": "first", "material": {}}, "material.token is required"),
            (auth, {"name": "first", "material": {"token": 1}}, "material.token must be a string"),
            (auth, {"name": "first", "material": {"token": " "}}, "material.token must be nonblank"),
            (auth, {"name": "first", "material": {"token": "fixture-secret", "fixture-secret-key": 1}},
             "unexpected credential fields"),
            ("install_package", {"path": 123}, "path must be a string"),
            ("prepare_package", {"name": "checklist", "kind": "bad"}, "kind must be"),
            ("uninstall_plugin", {"name": "demo", "purge_data": "yes"}, "purge_data must be a boolean"),
            ("manage_plugin", {"name": "checklist", "operation": "bad"}, "operation must be"),
        ])


def test_memory_argument_diagnostics(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "dreaming", management=True, memory=True):
        _check(invoke, [
            ("read_memory_history", {"query": 1}, "query must be a string"),
            ("read_memory_history", {"mem_ref": False}, "mem_ref must be a string"),
            ("read_memory_history", {"limit": -1}, "limit must be an integer from 1 to 50"),
            ("commit_memory_candidates", {}, "batch_id is required"),
            ("commit_memory_candidates", {"batch_id": 1}, "batch_id must be a string"),
            ("commit_memory_candidates", {"batch_id": ""}, "batch_id must contain"),
            ("commit_memory_candidates", {"batch_id": "example", "decision": "submit"}, "unexpected argument"),
            ("manage_memory_dreaming", {"operation": "configure"}, "config is required"),
        ])
