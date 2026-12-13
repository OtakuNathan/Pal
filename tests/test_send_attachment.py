from __future__ import annotations
from tests.core_factory import build_core

from pal.shared.tool_protocol import ToolCallIR, new_tool_call

import asyncio
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from pal.channel import ChannelRuntime, EndpointConfig, ResponseHandle, register_with_core as register_channel_with_core
from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase
from pal.channel.endpoints.socket_endpoint import SocketChannelEndpoint
from tests.legacy_host.runtime import PalCore
from tests.legacy_host.capabilities import register_with_core as register_core_with_core
from pal.execution import register_with_core as register_execution_with_core
from pal.foundation import AttachmentSpec, EventEnvelope
from pal.shared import EventKind, SourceKind
from tests.runtime_channel_providers import telegram_endpoint_module


_telegram_module = telegram_endpoint_module()
TelegramChannelEndpoint = _telegram_module.TelegramChannelEndpoint
_telegram_text_segments = _telegram_module._telegram_text_segments


class _AttachmentEndpoint(ChannelEndpointQueueBase):
    def __init__(self, endpoint: EndpointConfig) -> None:
        super().__init__(endpoint=endpoint)
        self.attachments: list[tuple[ResponseHandle, AttachmentSpec]] = []

    def normalize_raw(self, payload):
        return dict(payload or {})

    def send_reply(self, response_handle: ResponseHandle, text: str) -> None:
        _ = (response_handle, text)

    def send_attachment(self, response_handle: ResponseHandle, attachment: AttachmentSpec) -> None:
        self.attachments.append((response_handle, attachment))

    def inspect_health(self) -> dict[str, object]:
        return {"healthy": True}

    def inspect_auth_state(self) -> dict[str, object]:
        return {"authorized": True}


class _FakeTelegramBot:
    def __init__(self) -> None:
        self.documents: list[dict[str, object]] = []
        self.messages: list[dict[str, object]] = []

    async def send_message(self, **kwargs) -> None:
        self.messages.append(dict(kwargs))

    async def send_document(self, **kwargs) -> SimpleNamespace:
        document = kwargs.get("document")
        self.documents.append(dict(kwargs))
        assert document is not None
        assert not document.closed
        return SimpleNamespace(message_id=len(self.documents))


class SendAttachmentTests(unittest.IsolatedAsyncioTestCase):
    def _build_core_with_channel(self):
        core = build_core()
        register_core_with_core(core)
        register_execution_with_core(core.context)
        channel_runtime = ChannelRuntime()
        endpoint = _AttachmentEndpoint(
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock")
        )
        channel_runtime.register_endpoint(endpoint)
        register_channel_with_core(core.context, channel_runtime)
        core.publish_module_capabilities("execution")
        core.publish_module_capabilities("channel")
        return core, channel_runtime, endpoint

    def _start_turn(self, core: PalCore, endpoint: _AttachmentEndpoint):
        envelope = endpoint.emit_normalized(
            EventEnvelope(
                event_kind=EventKind.USER_MESSAGE,
                source_kind=SourceKind.CHANNEL,
                payload={"text": "send file"},
                correlation_id="turn-attachment",
            ),
            response_handle=ResponseHandle(
                endpoint_id=endpoint.endpoint.endpoint_id,
                reply_target={"session_id": "sess-1", "request_id": "req-1"},
            ),
        )
        assert envelope is not None
        return core.turn_manager.start(envelope)

    async def test_core_send_attachment_for_turn_queues_to_channel(self) -> None:
        core, channel_runtime, endpoint = self._build_core_with_channel()
        continuation = self._start_turn(core, endpoint)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "report.txt"
            path.write_text("hello", encoding="utf-8")

            result = await core.send_attachment_for_turn(
                continuation.turn_id,
                AttachmentSpec(path=str(path), caption="Report"),
            )

            self.assertEqual(result.status, "ok")
            self.assertTrue(endpoint.has_queued_attachments())
            channel_runtime.sync_endpoints()
            self.assertEqual(len(endpoint.attachments), 1)
            _, attachment = endpoint.attachments[0]
            self.assertEqual(attachment.file_name, "report.txt")
            self.assertEqual(attachment.caption, "Report")

    async def test_execution_tool_uses_core_turn_io_provider(self) -> None:
        core, channel_runtime, endpoint = self._build_core_with_channel()
        continuation = self._start_turn(core, endpoint)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "artifact.txt"
            path.write_text("artifact", encoding="utf-8")

            result = await core.context.execution_runtime.execute_tool_async(
                new_tool_call(
                    name="call_tool",
                    args={
                        "name": "send_channel_attachment",
                        "args": {"path": str(path), "caption": "Artifact"},
                    },
                ),
                turn_id=continuation.turn_id,
            )

            self.assertTrue(result.ok)
            self.assertEqual(result.status, "ok")
            channel_runtime.sync_endpoints()
            self.assertEqual(len(endpoint.attachments), 1)
            self.assertEqual(endpoint.attachments[0][1].caption, "Artifact")

    async def test_execution_tool_reports_structured_failures(self) -> None:
        core, _, endpoint = self._build_core_with_channel()
        self._start_turn(core, endpoint)

        missing_turn = await core.context.execution_runtime.execute_tool_async(
            new_tool_call(
                name="call_tool",
                args={"name": "send_channel_attachment", "args": {"path": "missing.txt"}},
            ),
            turn_id=None,
        )

        self.assertFalse(missing_turn.ok)
        self.assertEqual(missing_turn.structured["details"]["reason"], "turn_id_required")

    async def test_socket_endpoint_sends_attachment_payload(self) -> None:
        endpoint = SocketChannelEndpoint(
            endpoint=EndpointConfig(endpoint_id="socket_main", channel_kind="socket", binding_key="runtime.sock")
        )
        outbound: asyncio.Queue[dict[str, object]] = asyncio.Queue()
        endpoint.sessions["sess-1"] = SimpleNamespace(outbound=outbound, closed=False)

        endpoint.send_attachment(
            ResponseHandle(endpoint_id="socket_main", reply_target={"session_id": "sess-1", "request_id": "req-1"}),
            AttachmentSpec(path="/tmp/report.txt", caption="Report", file_name="report.txt", mime_type="text/plain"),
        )

        payload = outbound.get_nowait()
        self.assertEqual(payload["type"], "attachment")
        self.assertEqual(payload["request_id"], "req-1")
        self.assertEqual(payload["path"], "/tmp/report.txt")
        self.assertEqual(payload["file_name"], "report.txt")

    async def test_telegram_endpoint_sends_document(self) -> None:
        endpoint = TelegramChannelEndpoint(
            endpoint=EndpointConfig(endpoint_id="telegram_main", channel_kind="telegram", binding_key="chat:42")
        )
        bot = _FakeTelegramBot()
        endpoint.application = SimpleNamespace(bot=bot)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "report.txt"
            path.write_text("hello", encoding="utf-8")

            await endpoint._send_attachment_async(
                ResponseHandle(endpoint_id="telegram_main", reply_target={"chat_id": "42", "thread_id": "7"}),
                AttachmentSpec(path=str(path), caption="Report"),
            )

        self.assertEqual(len(bot.documents), 1)
        self.assertEqual(bot.documents[0]["chat_id"], 42)
        self.assertEqual(bot.documents[0]["message_thread_id"], 7)
        self.assertEqual(bot.documents[0]["filename"], "report.txt")
        self.assertEqual(bot.documents[0]["caption"], "Report")

    async def test_telegram_reply_requeues_when_application_is_not_running(self) -> None:
        endpoint = TelegramChannelEndpoint(
            endpoint=EndpointConfig(endpoint_id="telegram_main", channel_kind="telegram", binding_key="chat:42")
        )
        handle = ResponseHandle(endpoint_id="telegram_main", reply_target={"chat_id": "42"})
        endpoint.queue_reply("hello", response_handle=handle)

        emitted = endpoint.flush_outbox()

        self.assertEqual(len(endpoint.outbox), 1)
        self.assertEqual(emitted[0].event_kind, EventKind.REPLY_FAILED)
        self.assertIn("not running", emitted[0].payload["reason"])

        bot = _FakeTelegramBot()
        endpoint.application = SimpleNamespace(bot=bot)
        endpoint.flush_outbox()
        await asyncio.sleep(0.05)

        self.assertFalse(endpoint.outbox)
        self.assertEqual(str(bot.messages[0]["text"]).strip(), "hello")

    def test_telegram_segments_flatten_gfm_tables_to_readable_lists(self) -> None:
        segments = _telegram_text_segments(
            "# Pal Report\n\n"
            "| Item | Status | Detail |\n"
            "|------|--------|--------|\n"
            "| **Core** | OK | default |\n"
            "| MCP | OK | 8 tools |\n",
            limit=4096,
        )

        self.assertTrue(segments)
        self.assertTrue(all(segment.parse_mode == "MarkdownV2" for segment in segments))
        rendered = "".join(segment.rendered_text for segment in segments)
        self.assertNotIn("```", rendered)
        self.assertNotIn("\\| Item", rendered)
        self.assertIn("Status:", rendered)
        self.assertIn("Detail:", rendered)
        self.assertIn("Core", rendered)
        self.assertIn("\nStatus:", rendered)
        self.assertIn("\nDetail:", rendered)
        self.assertNotIn("OK; Detail", rendered)

    def test_telegram_segments_split_by_utf16_units_and_preserve_entities(self) -> None:
        import telegramify_markdown

        text = ("😀" * 20) + "\n\nA **bold** paragraph with [a link](https://example.com)."

        segments = _telegram_text_segments(text, limit=32)

        self.assertGreater(len(segments), 1)
        self.assertTrue(all(segment.parse_mode == "MarkdownV2" for segment in segments))
        self.assertTrue(
            all(
                telegramify_markdown.utf16_len(segment.fallback_text) <= 32
                for segment in segments
            )
        )
        self.assertIn("*bold*", "".join(segment.rendered_text for segment in segments))

    def test_telegram_segments_reopen_oversized_fenced_code_blocks(self) -> None:
        import telegramify_markdown

        text = "```python\n" + ("print('hello')\n" * 40) + "```"

        segments = _telegram_text_segments(text, limit=64)

        self.assertGreater(len(segments), 1)
        self.assertTrue(
            all(
                telegramify_markdown.utf16_len(segment.fallback_text) <= 64
                for segment in segments
            )
        )
        code_segments = [segment for segment in segments if "```" in segment.rendered_text]
        self.assertEqual(len(code_segments), len(segments))
        self.assertTrue(all(segment.rendered_text.count("```") == 2 for segment in code_segments))

    def test_telegram_segments_plain_fallback_is_utf16_safe(self) -> None:
        import telegramify_markdown

        text = "😀" * 40
        with patch.object(telegramify_markdown, "convert", side_effect=RuntimeError("parser failed")):
            segments = _telegram_text_segments(text, limit=32)

        self.assertGreater(len(segments), 1)
        self.assertTrue(all(segment.parse_mode is None for segment in segments))
        self.assertTrue(
            all(
                telegramify_markdown.utf16_len(segment.fallback_text) <= 32
                for segment in segments
            )
        )
        self.assertEqual("".join(segment.fallback_text for segment in segments), text)

    def test_telegram_segments_clamp_custom_limit_to_platform_maximum(self) -> None:
        import telegramify_markdown

        segments = _telegram_text_segments("😀" * 3000, limit=10000)

        self.assertGreater(len(segments), 1)
        self.assertTrue(
            all(
                telegramify_markdown.utf16_len(segment.fallback_text) <= 4096
                for segment in segments
            )
        )

    def test_telegram_segments_preserve_complete_plain_projection_across_edge_cases(self) -> None:
        import telegramify_markdown

        samples = (
            "# Heading\n\n" + ("A **bold and _nested_** paragraph.\n\n" * 20),
            "> A quoted line with `inline code`.\n> " + ("continued text " * 30),
            "- first item\n  - nested item\n- " + ("long final item " * 30),
            "[short label](https://example.com/" + ("very-long-path/" * 100) + ")",
            "Mixed 中文, accents café, and astral 😀🚀 characters. " * 30,
        )
        for limit in (16, 31, 64, 257):
            for sample in samples:
                normalized = _telegram_module._flatten_gfm_tables_for_telegram(sample).strip()
                expected_plain, _ = telegramify_markdown.convert(normalized)

                segments = _telegram_text_segments(sample, limit=limit)

                self.assertEqual(
                    "".join(segment.fallback_text for segment in segments).replace("\n", ""),
                    expected_plain.replace("\n", ""),
                )
                self.assertTrue(
                    all(
                        telegramify_markdown.utf16_len(segment.fallback_text) <= limit
                        for segment in segments
                    )
                )

    def test_send_attachment_is_indirect_and_discoverable(self) -> None:
        core, _, _ = self._build_core_with_channel()
        core.publish_module_capabilities("execution")
        core.publish_module_capabilities("channel")

        names = {
            contract["function"]["name"]
            for contract in core.tool_surface.build_llm_tool_contracts()
        }

        self.assertNotIn("send_channel_attachment", names)
        search = core.context.execution_runtime.execute_tool(
            new_tool_call(name="search_tools", args={"query": "send attachment", "top_k": 5})
        )
        self.assertTrue(search.ok)
        self.assertEqual(search.structured["hits"][0]["alias"], "send_channel_attachment")
        self.assertNotIn("aliases", search.structured["hits"][0])

    def test_attachment_discovery_covers_delivery_and_file_type_queries(self) -> None:
        core, _, _ = self._build_core_with_channel()
        runtime = core.context.execution_runtime
        try:
            for query in (
                "send_channel_attachment", "send attachment", "send channel file",
                "send image", "send documents", "send photo", "send pdf",
                "upload file", "deliver attachment", "share image", "return artifact",
            ):
                with self.subTest(query=query):
                    result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query}))
                    self.assertTrue(result.ok)
                    self.assertEqual([hit["alias"] for hit in result.structured["hits"]],
                                     ["send_channel_attachment"])
                    self.assertIn("path", result.structured["hits"][0]["input_contract"]["properties"])
            for query, owner in (("git upload file", "git"), ("llm send attachment", "llm")):
                with self.subTest(query=query):
                    self.assertEqual(runtime._search_keywords(runtime.registry_generation, {"query": query})["hits"], [])
                    result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query}))
                    self.assertEqual([hit["alias"] for hit in result.structured["hits"]], ["send_channel_attachment"])
                    self.assertIn(owner, result.structured["hits"][0]["unmatched_terms"])
                    self.assertIn("not proof", result.structured["usage_hint"])
                    scoped = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query, "domain": owner}))
                    self.assertEqual(scoped.structured["hits"], [])
            for query in ("read image", "write document"):
                with self.subTest(query=query):
                    result = runtime.execute_tool(new_tool_call(name="search_tools", args={"query": query}))
                    self.assertEqual(result.structured["hits"], [])
        finally:
            runtime.shutdown()

    async def test_llm_alias_send_attachment_uses_async_turn_context(self) -> None:
        core, channel_runtime, endpoint = self._build_core_with_channel()
        continuation = self._start_turn(core, endpoint)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "alias-artifact.txt"
            path.write_text("artifact", encoding="utf-8")

            result = await core.context.execution_runtime.execute_tool_async(
                new_tool_call(
                    name="call_tool",
                    args={
                        "name": "send_channel_attachment",
                        "args": {"path": str(path), "caption": "Alias"},
                    },
                ),
                turn_id=continuation.turn_id,
            )

            self.assertTrue(result.ok)
            self.assertEqual(result.status, "ok")
            channel_runtime.sync_endpoints()
            self.assertEqual(len(endpoint.attachments), 1)
            self.assertEqual(endpoint.attachments[0][1].caption, "Alias")

    async def test_call_tool_invokes_indirect_send_attachment(self) -> None:
        core, channel_runtime, endpoint = self._build_core_with_channel()
        continuation = self._start_turn(core, endpoint)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "call-tool-artifact.txt"
            path.write_text("artifact", encoding="utf-8")

            result = await core.context.execution_runtime.execute_tool_async(
                new_tool_call(
                    name="call_tool",
                    args={
                        "name": "send_channel_attachment",
                        "args": {"path": str(path), "caption": "Call Tool"},
                    },
                ),
                turn_id=continuation.turn_id,
            )

            self.assertTrue(result.ok)
            self.assertEqual(result.status, "ok")
            channel_runtime.sync_endpoints()
            self.assertEqual(len(endpoint.attachments), 1)


if __name__ == "__main__":
    unittest.main()
