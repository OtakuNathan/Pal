"""Exercise both consent modes via a real private channel. No shell or credentials."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

import pytest

from tests.isolated_demo.developer.test_native_active_tools import _start_model_server, _text_reply, _tool_calls_reply
from tests.native_service_fixture import installed_services
from tests.test_native_channel_management import _providers
from tests.test_native_sidecar_host import install, mapped_without_interpreter


def configure(root, connection, variant):
    _providers(root, connection)
    (root / "emit").write_text("Try one test handler.")
    target = root / "channel/providers/fixture-provider/native_physical.py"
    target.write_text(target.read_text().replace(
        '        self.trace("start")',
        '''        from pal.execution.native_approval import attach_presenter, Decision
        async def show(card):
            assert self.binding.endpoint == "first"
            assert "private-target" in card.reply_target and card.scope
            if (self.root / "dated").exists():
                import time
                assert card.expires_at > time.time() + 300
            else:
                assert card.expires_at is None
            self.trace("card")
            return Decision((self.root / "answer").read_text())

        if (self.root / "answer").exists():
            self.detach = attach_presenter(self.binding.runtime_root, self.binding.endpoint,
                                           self.binding.kind, show)
        self.trace("start")''').replace(
        '        self.trace("stop")',
        '''        if hasattr(self, "detach"):
            self.detach()
        self.trace("stop")'''))
    if variant == "on_request-dated-approved":
        (root / "dated").touch()
    if variant != "unavailable":
        (root / "answer").write_text("denied" if variant == "denied" else "approved")
    install(root, {"residency": "on_demand"})
    plugin = root / "plugins/community/fixture"
    prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])
    script = plugin / "sidecar.py"
    script.write_text('''import os, time
from pathlib import Path
from pal.plugins.sidecar import Plugin, Result, request_approval
from pal.execution.native_approval import Decision, Prompt

class Example(Plugin):
    def authorize(self, request):
        return request["arguments"]["value"] != "policy"

app = Example("fixture")
@app.tool(is_parallel_safe=False, alias="consent_test", canonical="fixture.consent", description="Test an approval",
          use_when="Checking a private connector", do_not_use_when="Acting on data",
          requires_approval=True, consent="MODE",
          input_schema={"type":"object", "properties":{"value":{"type":"string"}}, "required":["value"]})
async def run(args):
    if "MODE" == "on_request":
        expiry = time.time() - 10 if args["value"] == "expired" else None
        if args["value"] == "on_request-dated-approved":
            expiry = time.time() + 600
        result = await request_approval(Prompt("Approve a harmless marker?", expiry))
        if result != Decision.APPROVED:
            return Result("Test refused " + result.value, "not_started", ok=False, retry="do_not_retry")
        assert await request_approval(Prompt("Replay?", expiry)) == Decision.CANCELLED
    Path("confirmed").touch()
    return Result("Test accepted", "applied")

app.run()
'''.replace('MODE', variant.split("-")[0] if "-" in variant else "on_request"))
    data = subprocess.check_output(
        [prefix / "bin/python", "-B", script, "--describe"], cwd=root,
        env={"PYTHONPATH": str(prefix / "lib/pal-native")},
    )
    (plugin / "sidecar.json").write_bytes(data)


@pytest.mark.parametrize("case", ["required-approved", "on_request-approved", "on_request-dated-approved", "denied", "policy", "unavailable", "expired"])
def test_portal_consent(case):
    seen = []

    def model(req):
        seen.append(req)
        if len(seen) == 1:
            return _tool_calls_reply("first", [("probe", "call_tool", {
                "alias": "consent_test", "arguments": {"value": case},
            })])
        return _text_reply("end", "Done.")

    server, url = _start_model_server(model)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, channel_fixture=lambda path, db: configure(path, db, case)) as proc:
                mapped_without_interpreter(proc.pid)
                until = time.monotonic() + 8
                while not (root / "reply").exists() and time.monotonic() < until:
                    time.sleep(.01)
            assert len(seen) == 2
            receipt = json.dumps(seen[-1]["messages"][-1])
            granted = case.endswith("approved")
            assert ("Test accepted" in receipt) == granted, receipt
            assert (root / "sidecars/fixture/confirmed").exists() == granted, receipt
            assert "private-target" not in receipt
            if not granted:
                assert ("denied" if case == "policy" else case) in receipt, receipt
            assert (root / "trace").read_text().count("card first old") == int(granted or case == "denied")
    finally:
        server.shutdown()
        server.server_close()
