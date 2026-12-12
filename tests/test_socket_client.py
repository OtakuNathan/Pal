from __future__ import annotations

import io
from pathlib import Path
import unittest
from unittest.mock import patch

from pal.socket_client import run_tty, send_message


class _FakeWriter:
    def __init__(self) -> None:
        self.written = b""
        self.closed = False

    def write(self, data: bytes) -> None:
        self.written += data

    async def drain(self) -> None:
        return None

    def close(self) -> None:
        self.closed = True

    async def wait_closed(self) -> None:
        return None


class PalV2SocketClientTests(unittest.IsolatedAsyncioTestCase):
    async def test_terminal_failure_keeps_piped_diagnostic(self) -> None:
        for interactive, expected in ((True, "Readable failure"), (False, "raw diagnostic")):
            writer = _FakeWriter()
            event = {"type": "error", "request_id": "req-1", "error_text": "raw diagnostic",
                     "error_display": "Readable failure"}
            stderr = io.StringIO()
            with (
                patch.object(stderr, "isatty", return_value=interactive),
                patch("pal.socket_client.sys.stderr", stderr),
                patch("pal.socket_client.uuid4", return_value="req-1"),
                patch("pal.socket_client.asyncio.open_unix_connection", return_value=(object(), writer)),
                patch("pal.socket_client.read_socket_message", side_effect=[event]),
            ):
                transcript = await send_message(Path("/tmp/pal.sock"), "ping")
            self.assertEqual(stderr.getvalue().strip(), f"[error] {expected}")
            self.assertEqual(transcript.finish_reason, "error")
            self.assertTrue(writer.closed)

    async def test_llm_done_stop_finishes_streamed_reply(self) -> None:
        writer = _FakeWriter()
        events = iter(
            [
                {"type": "text_delta", "request_id": "req-1", "text": "pong"},
                {"type": "llm_done", "request_id": "req-1", "finish_reason": "stop"},
            ]
        )

        async def fake_open_unix_connection(_path: str):
            return object(), writer

        async def fake_read_socket_message(_reader):
            return next(events)

        with patch("pal.socket_client.uuid4", return_value="req-1"):
            with patch("pal.socket_client.asyncio.open_unix_connection", side_effect=fake_open_unix_connection):
                with patch("pal.socket_client.read_socket_message", side_effect=fake_read_socket_message):
                    transcript = await send_message(Path("/tmp/pal.sock"), "ping")

        self.assertEqual(transcript.text_parts, ["pong"])
        self.assertEqual(transcript.finish_reason, "stop")
        self.assertTrue(writer.closed)

    async def test_llm_done_tool_calls_does_not_finish_turn(self) -> None:
        writer = _FakeWriter()
        events = iter(
            [
                {
                    "type": "op_tool_call",
                    "request_id": "req-1",
                    "op_tool_call": {"name": "op_probe", "args": {}},
                },
                {"type": "llm_done", "request_id": "req-1", "finish_reason": "tool_calls"},
                {"type": "text_delta", "request_id": "req-1", "text": "done"},
                {"type": "llm_done", "request_id": "req-1", "finish_reason": "stop"},
            ]
        )

        async def fake_open_unix_connection(_path: str):
            return object(), writer

        async def fake_read_socket_message(_reader):
            return next(events)

        with patch("pal.socket_client.uuid4", return_value="req-1"):
            with patch("pal.socket_client.asyncio.open_unix_connection", side_effect=fake_open_unix_connection):
                with patch("pal.socket_client.read_socket_message", side_effect=fake_read_socket_message):
                    transcript = await send_message(Path("/tmp/pal.sock"), "ping")

        self.assertEqual([tool["name"] for tool in transcript.tool_calls], ["op_probe"])
        self.assertEqual(transcript.text_parts, ["done"])
        self.assertEqual(transcript.finish_reason, "stop")

    async def test_tty_reuses_socket_for_multiple_turns(self) -> None:
        writer = _FakeWriter()
        events = iter(
            [
                {"type": "text_delta", "request_id": "req-1", "text": "one"},
                {"type": "done", "request_id": "req-1", "finish_reason": "stop"},
                {"type": "text_delta", "request_id": "req-2", "text": "two"},
                {"type": "done", "request_id": "req-2", "finish_reason": "stop"},
            ]
        )
        ids = iter(["req-1", "req-2"])
        inputs = iter(["hello", "/status", "/exit"])

        async def fake_open_unix_connection(_path: str):
            return object(), writer

        async def fake_read_socket_message(_reader):
            return next(events)

        def fake_input(_prompt: str) -> str:
            return next(inputs)

        with patch("pal.socket_client.uuid4", side_effect=lambda: next(ids)):
            with patch("pal.socket_client.asyncio.open_unix_connection", side_effect=fake_open_unix_connection):
                with patch("pal.socket_client.read_socket_message", side_effect=fake_read_socket_message):
                    await run_tty(Path("/tmp/pal.sock"), input_fn=fake_input)

        self.assertIn(b"req-1", writer.written)
        self.assertIn(b"hello", writer.written)
        self.assertIn(b"user_message", writer.written)
        self.assertIn(b"req-2", writer.written)
        self.assertIn(b"/status", writer.written)
        self.assertIn(b"slash_command", writer.written)
        self.assertTrue(writer.closed)


def test_tty_reports_connection_failure_as_false():
    from unittest.mock import AsyncMock
    import asyncio
    from pal.tty.ui import TtyRepl
    renderer = AsyncMock()
    repl = TtyRepl(
        Path('/tmp/missing-pal-review.sock'),
        open_unix_connection=AsyncMock(side_effect=ConnectionRefusedError('stale socket')),
        read_message=AsyncMock(), request_id_factory=lambda: 'request', renderer=renderer,
    )
    assert asyncio.run(repl.run(input_fn=lambda _: '/quit')) is False
    assert 'PAL_HOME' in renderer.error.call_args.args[1]
