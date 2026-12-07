"""Private standalone native prompt/history/model/journal composition."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import threading

import pytest


@pytest.mark.parametrize("mode", ["json", "stream"])
def test_native_prompt_model_checkpoint_restart(mode):
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model host build not supplied")
    root = Path(root).resolve()
    driver = root / "native_prompt_model_driver"
    if not driver.exists():
        pytest.skip("independent prompt/model driver not built")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            number = len(seen)
            answer = f"private answer {number}"
            if mode == "stream":
                frames = [
                    {"id": f"provider-{number}", "model": "offline", "choices": [
                        {"index": 0, "delta": {"role": "assistant", "content": None}}]},
                    {"choices": [{"index": 0, "delta": {"content": answer}}]},
                    {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
                    {"choices": [], "usage": {"prompt_tokens": 20, "completion_tokens": 4}},
                ]
                data = b"".join(f"data: {json.dumps(frame)}\n\n".encode() for frame in frames) + b"data: [DONE]\n\n"
            else:
                data = json.dumps({"id": f"provider-{number}", "model": "offline", "choices": [
                    {"index": 0, "message": {"role": "assistant", "content": answer}, "finish_reason": "stop"}],
                    "usage": {"prompt_tokens": 20, "completion_tokens": 4}}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream" if mode == "stream" else "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        command = [str(driver), str(root / "pal_model_openai_completion.so"),
                   f"http://127.0.0.1:{server.server_port}/v1", mode]
        if os.environ.get("PAL_NATIVE_PROMPT_MODEL_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60,
                                stdin=subprocess.DEVNULL,
                                env={**os.environ, "PYTHONHOME": "/pal-fixture-no-python", "PYTHONPATH": "/pal-fixture-no-python"})
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert "checkpoint restart passed" in result.stdout
        assert len(seen) == 2  # discarded preparation was never sent
        assert all(path == "/v1/chat/completions" and body["model"] == "offline" for path, body in seen)
        first, second = [body for _, body in seen]
        assert all(not body.get("tools") and bool(body.get("stream")) == (mode == "stream") for body in (first, second))

        def content(message):
            raw = message["content"]
            return raw if isinstance(raw, str) else "".join(part["text"] for part in raw if part["type"] == "text")

        def rows(body):
            return [(message["role"], content(message)) for message in body["messages"]]

        before, after = rows(first), rows(second)
        # Portable prompt layout's exact stable instruction markup, merged
        # by the existing completion shape's adjacent-system rule.
        fixed = (
            '<identity>\nprivate fixed prompt\n</identity>\n\n'
            '<persona>\n<pal_defaults key="persona">\nprivate persona\n</pal_defaults>\n</persona>\n\n'
            '<operating_guidance>\n<pal_defaults key="operating_guidance">\nprivate guidance\n</pal_defaults>\n</operating_guidance>'
        )
        legacy = os.environ.get("PAL_NATIVE_PROMPT_LEGACY_ROOT")
        if legacy:
            # Run the original renderer in a separate interpreter against
            # the pinned checkout rather than importing the native facade.
            legacy = Path(legacy).resolve()
            source = r"""
from pathlib import Path
import json
import sys
from types import SimpleNamespace
sys.path.insert(0, str(Path(sys.argv[1]) / "src"))
import pal
assert Path(pal.__file__).resolve().is_relative_to(Path(sys.argv[1]) / "src")
from pal.core.prompt_compiler import PromptCompiler
from pal.shared.prompting import PromptIRBlock
compiler = PromptCompiler(SimpleNamespace(execution_runtime=SimpleNamespace(project_llm_text=str)))
system = compiler._render_system_blocks((PromptIRBlock(block_id="identity", title="Identity", content="private fixed prompt"),))
developer = compiler._render_system_blocks((
    PromptIRBlock(block_id="persona", title="Persona Defaults", content="private persona"),
    PromptIRBlock(block_id="operating_guidance", title="Operating Guidance", content="private guidance"),
))
print(json.dumps(system + "\n\n" + developer))
"""
            oracle = subprocess.run([sys.executable, "-I", "-c", source, str(legacy)], cwd=legacy,
                                    capture_output=True, text=True, timeout=15)
            assert oracle.returncode == 0, oracle.stderr
            assert json.loads(oracle.stdout) == fixed
        assert before[0] == ("system", fixed)
        assert all(role == "user" for role, _ in before[1:])
        assert "first question" in "".join(text for _, text in before[1:])
        assert "private clarification" in "".join(text for _, text in before[1:])
        assert after[:len(before)] == before
        assert after[len(before):] == [("assistant", "private answer 1"), ("user", "second question")]
        assert "prompt_context_state" not in json.dumps([first, second])
        if os.environ.get("PAL_NATIVE_PROMPT_MODEL_MEMCHECK") == "1":
            print(result.stderr)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(2)
