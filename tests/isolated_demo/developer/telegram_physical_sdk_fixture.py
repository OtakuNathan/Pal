"""Offline Telegram SDK substitute; no network client or real credential."""
from __future__ import annotations

import asyncio
import json
import os
from types import SimpleNamespace


class Update:
    pass


class ReactionTypeEmoji:
    def __init__(self, emoji):
        self.emoji = emoji


class InlineKeyboardButton:
    def __init__(self, *, text, callback_data):
        self.text = text
        self.callback_data = callback_data


class InlineKeyboardMarkup:
    def __init__(self, keyboard):
        self.keyboard = keyboard


class ForceReply:
    def __init__(self, *, selective):
        self.selective = selective


class BadRequest(Exception):
    pass


class HTTPXRequest:
    def __init__(self, **kwargs):
        pass


class TypeHandler:
    def __init__(self, update_type, callback):
        assert update_type is Update
        self.callback = callback


def _event(kind, **fields):
    print(json.dumps({"event": kind, **fields}), flush=True)


class Bot:
    async def send_chat_action(self, **kwargs):
        assert kwargs["chat_id"] == 100 and kwargs["action"] == "typing"
        _event("telegram_typing")

    def __init__(self, app):
        self.app = app
        self.next_message = 1000

    async def set_my_commands(self, *, commands):
        _event("telegram_command_menu", commands=[{"command": item.command, "description": item.description} for item in commands])
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "command-menu-failure":
            raise OSError("offline menu update failed")

    async def set_chat_menu_button(self, *, menu_button):
        _event("telegram_command_menu_button")

    async def send_document(self, *, document, **kwargs):
        assert kwargs["chat_id"] == 100 and document.read() == b"private working note"
        _event("telegram_document", **kwargs)
        self.next_message += 1
        return SimpleNamespace(message_id=self.next_message - 1)

    async def send_message(self, **kwargs):
        assert kwargs["chat_id"] == 100
        markup = kwargs.pop("reply_markup", None)
        identity = self.next_message
        self.next_message += 1
        if isinstance(markup, InlineKeyboardMarkup):
            if (os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "model-menu-card"
                    and not getattr(self, "_slow_menu_seen", False)):
                self._slow_menu_seen = True
                # A healthy keyboard may take longer than the old native watchdog.
                await asyncio.sleep(5.4)
            if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "cache-owner-fallback-dismiss":
                assert "There is no eligible cache anchor to renew" in kwargs["text"].replace("\\", ""), kwargs["text"]
            elif os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "cache-owner-paid-failed":
                assert "The heartbeat did not confirm a warm-cache renewal" in kwargs["text"].replace("\\", ""), kwargs["text"]
            elif os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "cache-owner-paid-reasoning":
                assert "The provider removed replayed reasoning" in kwargs["text"].replace("\\", ""), kwargs["text"]
            buttons = {button.text: button.callback_data for row in markup.keyboard for button in row}
            # The hot-compact probe checks both the candidate text and its
            # keyboard. Other memory review probes consume the keyboard only.
            hot_review = (os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "cache-owner-hot-proposal"
                          and any(token.startswith("mr1:") for token in buttons.values()))
            if hot_review or any(token.startswith(("mm1:", "cp1:", "mc1:")) for token in buttons.values()):
                self.app.cards.put_nowait(("text", identity, kwargs["text"]))
            _event("telegram_keyboard", message_id=identity, labels=list(buttons), text=kwargs["text"])
            self.app.cards.put_nowait(("keyboard", identity, buttons))
        elif isinstance(markup, ForceReply):
            _event("telegram_prompt", message_id=identity)
            self.app.cards.put_nowait(("prompt", identity, kwargs["text"]))
        else:
            _event("telegram_send", **kwargs)
            if "Memory review complete" in kwargs["text"]:
                self.app.cards.put_nowait(("resolve", identity, {}))
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "task-notice-lost" and kwargs["text"] == "Observation complete":
            raise TimeoutError("offline lost task receipt")
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "send-failure" and "answer 1" in kwargs["text"]:
            raise OSError("offline delivery unknown")
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "cache-owner-unknown" and isinstance(markup, InlineKeyboardMarkup):
            raise OSError("offline cache card receipt unknown")
        await asyncio.sleep(.02)
        mode = os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE", "")
        if markup is None and (mode in ("same-actor-controls", "model-controls", "model-confirmation-card", "reset-confirmation-card", "model-menu-card", "control-panel-card", "cache-panel-card") or mode.startswith("cache-owner-")):
            self.app.cards.put_nowait(("text", identity, kwargs["text"]))
        return SimpleNamespace(message_id=identity)

    async def pin_chat_message(self, *, chat_id, message_id, disable_notification):
        assert chat_id == 100 and disable_notification
        _event("checklist_pin", message_id=message_id)

    async def unpin_chat_message(self, *, chat_id, message_id):
        assert chat_id == 100
        _event("checklist_unpin", message_id=message_id)

    async def delete_message(self, *, chat_id, message_id):
        assert chat_id == 100
        _event("checklist_delete", message_id=message_id)
        self.app.cards.put_nowait(("deleted", message_id, ""))

    async def edit_message_text(self, *, chat_id, message_id, text, reply_markup=None, parse_mode=None):
        assert chat_id == 100 and parse_mode in (None, "MarkdownV2")
        if reply_markup is None:
            if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "checklist-echo":
                _event("checklist_edit", message_id=message_id, text=text)
            elif "Memory review complete" in text:
                _event("telegram_review_resolved", message_id=message_id, text=text)
                self.app.cards.put_nowait(("resolve", message_id, {}))
            elif os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") in ("control-panel-card", "cache-panel-card"):
                _event("telegram_panel_resolved", message_id=message_id, text=text)
                self.app.cards.put_nowait(("text", message_id, text))
            else:
                _event("telegram_switch_receipt", message_id=message_id, text=text)
            return SimpleNamespace(message_id=message_id)
        buttons = {button.text: button.callback_data for row in reply_markup.keyboard for button in row}
        _event("telegram_edit", message_id=message_id, widths=[len(row) for row in reply_markup.keyboard])
        _event("telegram_keyboard", message_id=message_id, labels=list(buttons), text=text)
        if not all(token.startswith("mr1:") for token in buttons.values()):
            self.app.cards.put_nowait(("text", message_id, text))
        self.app.cards.put_nowait(("keyboard", message_id, buttons))
        return SimpleNamespace(message_id=message_id)

    async def edit_message_reply_markup(self, *, chat_id, message_id, reply_markup):
        assert chat_id == 100 and reply_markup is None
        _event("telegram_keyboard_revoked", message_id=message_id)
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE", "").startswith("cache-owner-"):
            self.app.cards.put_nowait(("withdraw", message_id, {}))

    async def get_file(self, file_id):
        if file_id == "offline-document":
            data = b"private-document-content"
            async def download_document():
                return bytearray(data)
            return SimpleNamespace(file_size=len(data), download_as_bytearray=download_document, file_path="private-fixture-path")
        assert file_id == "offline-image"
        async def download():
            return bytearray(b"abc")
        return SimpleNamespace(file_size=3, download_as_bytearray=download, file_path="private-fixture-path")

    async def set_message_reaction(self, *, chat_id, message_id, reaction):
        assert chat_id == 100
        _event("telegram_reaction", message=message_id)


class App:
    def __init__(self):
        self.cards = asyncio.Queue()
        self.bot = Bot(self)
        self.updater = self
        self.running = False
        self.handler = None
        self.task = None

    async def initialize(self):
        _event("telegram_initialize")
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "startup-failure":
            raise OSError("offline startup refusal")

    async def start(self):
        self.running = True

    def add_handler(self, handler):
        self.handler = handler.callback

    def add_error_handler(self, handler):
        pass

    async def start_polling(self, *, drop_pending_updates, **kwargs):
        assert not drop_pending_updates
        self.task = asyncio.create_task(self._feed())

    async def _feed(self):
        async def answer(text):
            _event("telegram_callback_refused", text=text)
        def message(text, identity, user=200):
            return SimpleNamespace(text=text, message_id=identity, message_thread_id=7,
                                   chat=SimpleNamespace(id=100), from_user=SimpleNamespace(id=user))
        await asyncio.sleep(.03)
        mode = os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE")
        if mode == "checklist-echo":
            await self.handler(SimpleNamespace(callback_query=None, effective_message=message("Check progress", 11)), None)
            try:
                await asyncio.wait_for(self.cards.get(), 5)
            finally:
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message("/quit", 13)), None)
            return
        if mode == "same-actor-controls":
            from pathlib import Path

            marker = Path(os.environ["PAL_FIXTURE_CONTROL_DIR"])
            async def post(text, identity):
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message(text, identity)), None)

            await post("HOLD_MAIN", 11)
            async with asyncio.timeout(8):
                while not (marker / "main-started").exists():
                    await asyncio.sleep(.01)
                for i, (command, reply) in enumerate((("/control", "Pal Control Panel"), ("/status", "Pal status"),
                                                      ("/btw SIDE_QUERY", "SIDE_REPLY"),
                                                      ("/interrupt", "Interrupt requested")), 12):
                    await post(command, i)
                    kind, _, text = await self.cards.get()
                    assert kind == "text" and reply in text.replace(chr(92), ""), text
                (marker / "controls-complete").touch()
                await post("/quit", 16)
            return
        if mode.startswith("execution-consent-"):
            await self.handler(SimpleNamespace(callback_query=None, effective_message=message("Check consent.", 11)), None)
            await self.handler(SimpleNamespace(callback_query=None, effective_message=message("Include this clarification.", 12)), None)
            await self.handler(SimpleNamespace(callback_query=None, effective_message=message("/quit", 13)), None)
            kind, identity, buttons = await asyncio.wait_for(self.cards.get(), 10)
            assert kind == "keyboard"
            await asyncio.sleep(.1)
            async def selected(text):
                _event("telegram_consent", text=text)
            label = "Approve once" if mode.endswith("accept") else "Reject"
            attempts = [(201, 7, identity), (200, 8, identity), (200, 7, identity + 1),
                        (200, 7, identity), (200, 7, identity)]
            for serial, (actor, thread, mid) in enumerate(attempts):
                origin = message("", mid)
                origin.message_thread_id = thread
                query = SimpleNamespace(id=f"decision-{serial}", from_user=SimpleNamespace(id=actor),
                                        message=origin, answer=selected, data=buttons[label])
                await self.handler(SimpleNamespace(callback_query=query, effective_message=None), None)
            return
        if mode in ("task-memory-invalid", "task-rebind", "daily-passive"):
            return
        if mode == "task-memory":
            for serial, label in enumerate(("Accept", "Submit accepted items")):
                kind, identity, buttons = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "keyboard" and label in buttons, (kind, buttons)
                await asyncio.sleep(.12)
                async def selected(text):
                    _event("telegram_task_review_callback", text=text)
                query = SimpleNamespace(id=f"task-memory-{serial}", from_user=SimpleNamespace(id=200),
                                        message=message("", identity), answer=selected, data=buttons[label])
                await self.handler(SimpleNamespace(callback_query=query, effective_message=None), None)
            return
        if mode in ("task-notice", "task-notice-lost", "task-card"):
            from pathlib import Path
            # This simulated user specifically needs the workflow device.
            async with asyncio.timeout(20):
                while not Path(__file__).with_name("workflow-ready").exists():
                    await asyncio.sleep(.02)
            await self.handler(SimpleNamespace(callback_query=None, effective_message=message("Prepare a note.", 11)), None)
            if mode == "task-card":
                kind, identity, buttons = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "keyboard" and set(buttons) == {"Public"}
                assert (await asyncio.wait_for(self.cards.get(), 5))[0] == "prompt"
                await asyncio.sleep(.1)
                async def selected(text):
                    _event("telegram_task_callback", text=text)
                query = SimpleNamespace(id="task-1", from_user=SimpleNamespace(id=200),
                                        message=message("", identity), answer=selected, data=buttons["Public"])
                await self.handler(SimpleNamespace(callback_query=query, effective_message=None), None)
            return
        unpaired = message("unpaired", 9, 999)
        if mode in ("review-reject", "review-edit", "model-confirmation-card", "reset-confirmation-card", "model-menu-card", "control-panel-card", "cache-panel-card"):
            unpaired.chat.id = 999
        await self.handler(SimpleNamespace(callback_query=None, effective_message=unpaired), None)
        await self.handler(SimpleNamespace(callback_query=SimpleNamespace(
            from_user=SimpleNamespace(id=200), message=message("", 10), answer=answer,
            data="old-opaque-callback")), None)
        mode = os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE")
        if mode in ("review-reject", "review-edit"):
            await self._review(mode, message)
            return
        if mode.startswith("cache-owner-"):
            async def emit(text, identity):
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message(text, identity)), None)

            async def next_event():
                return await asyncio.wait_for(self.cards.get(), 8)

            async def notice(expected):
                text = await next_event()
                assert text[0] == "text" and expected in text[2].replace("\\", ""), text
                kind, card_id, buttons = await next_event()
                assert kind == "keyboard" and set(buttons) == {"Compact now", "Dismiss this reminder", "Disable reminders"}, (kind, buttons)
                # The SDK queue is ahead of the actual native physical join.
                if mode != "cache-owner-early-stop":
                    await asyncio.sleep(.10)
                return card_id, buttons

            serial = 0
            async def click(identity, token, *, thread=7, user=200):
                nonlocal serial
                serial += 1
                async def answer(text):
                    _event("telegram_cache_callback", serial=serial, text=text)
                msg = message("", identity, user)
                msg.message_thread_id = thread
                query = SimpleNamespace(id=f"cache-fixture-{serial}", from_user=SimpleNamespace(id=user),
                                        message=msg, answer=answer, data=token)
                await self.handler(SimpleNamespace(callback_query=query, effective_message=None), None)

            async def withdrawal_and_reply(card_id, expected):
                found = set()
                while found != {"withdraw", "text"}:
                    kind, identity, value = await next_event()
                    if kind == "withdraw":
                        assert identity == card_id
                    elif kind == "text":
                        assert expected in value.replace("\\", ""), value
                    else:
                        raise AssertionError((kind, identity, value))
                    assert kind not in found
                    found.add(kind)

            await emit("first cache-owner ordinary question", 20)
            if mode in {"cache-owner-paid-failed", "cache-owner-paid-reasoning"}:
                text = await next_event()
                assert text[0] == "text" and "answer 1" in text[2], text
                kind, identity, buttons = await asyncio.wait_for(self.cards.get(), 12)
                assert kind == "keyboard" and set(buttons) == {"Compact now", "Dismiss this reminder", "Disable reminders"}
                await asyncio.sleep(.1)
                await click(identity, buttons["Dismiss this reminder"])
                await withdrawal_and_reply(identity, "Cache reminder dismissed")
                await emit("/quit", 23)
                closing = await next_event()
                assert closing[0] == "text" and "Closing native dialogue" in closing[2], closing
                return
            if mode in {"cache-owner-hot", "cache-owner-hot-failed", "cache-owner-hot-cancel", "cache-owner-hot-proposal"}:
                answer = await next_event()
                assert answer[0] == "text" and "answer 1" in answer[2], answer
                if mode == "cache-owner-hot-cancel":
                    from pathlib import Path
                    marker = Path(os.environ["PAL_NATIVE_PAID_FIXTURE_MARKER"])
                    async def wait_started():
                        while not marker.exists():
                            await asyncio.sleep(.02)
                    await asyncio.wait_for(wait_started(), 25)
                    await emit("second cache-owner ordinary question", 21)
                else:
                    result = await asyncio.wait_for(self.cards.get(), 25)
                    expected = "Context compacted after cache keep-alive" if mode in {"cache-owner-hot", "cache-owner-hot-proposal"} else "automatic warm compact did not complete"
                    assert result[0] == "text" and expected in result[2].replace("\\", ""), result
                    if mode == "cache-owner-hot-proposal":
                        details = await next_event()
                        assert details[0] == "text" and "Private hot candidate" in details[2], details
                        kind, identity, buttons = await next_event()
                        assert kind == "keyboard" and "Reject" in buttons, (kind, buttons)
                        await asyncio.sleep(.1)
                        await click(identity, buttons["Reject"])
                        while True:
                            kind, identity, buttons = await next_event()
                            if kind == "keyboard":
                                assert "Finish without saving" in buttons, buttons
                                break
                            assert kind in ("withdraw", "text"), kind
                        await asyncio.sleep(.1)
                    await emit("second cache-owner ordinary question", 21)
                second = await next_event()
                assert second[0] == "text" and "answer 2" in second[2], second
                await emit("/quit", 22)
                closing = await next_event()
                assert closing[0] == "text" and "Closing native dialogue" in closing[2], closing
                return
            if mode in {"cache-owner-paid", "cache-owner-paid-cancel"}:
                answer = await next_event()
                assert answer[0] == "text" and "answer 1" in answer[2], answer
                if mode == "cache-owner-paid-cancel":
                    from pathlib import Path
                    marker = Path(os.environ["PAL_NATIVE_PAID_FIXTURE_MARKER"])
                    async def wait_started():
                        while not marker.exists():
                            await asyncio.sleep(.02)
                    await asyncio.wait_for(wait_started(), 12)
                    expected = "1 attempts (0 successful, 1 failed)"
                else:
                    await asyncio.sleep(17.3)
                    expected = "2 attempts (2 successful, 0 failed)"
                await emit("/status", 21)
                status = await next_event()
                assert status[0] == "text" and expected in status[2].replace("\\", ""), status
                await emit("/quit", 22)
                closing = await next_event()
                assert closing[0] == "text" and "Closing native dialogue" in closing[2], closing
                return
            card_id, buttons = await notice("answer 1")
            if mode in ("cache-owner-stop", "cache-owner-early-stop", "cache-owner-unknown"):
                # Ask the test harness to stop its own resident while the
                # provider is alive to process withdrawal and quiesce.
                from pathlib import Path
                Path(os.environ["PAL_FIXTURE_STOP_REQUEST"]).touch()
                return
            await click(card_id + 99, buttons["Dismiss this reminder"])
            await click(card_id, buttons["Dismiss this reminder"], thread=99)
            await click(card_id, buttons["Dismiss this reminder"], user=201)
            if mode == "cache-owner-expire":
                kind, expired, _ = await next_event()
                assert (kind, expired) == ("withdraw", card_id)
            elif mode == "cache-owner-disable":
                await click(card_id, buttons["Disable reminders"])
                await withdrawal_and_reply(card_id, "Compaction reminders before cache expiry are disabled")
                await emit("ordinary after disabling", 21)
                reply = await next_event()
                assert reply[0] == "text" and "answer 2" in reply[2]
                await asyncio.sleep(.25)
            elif mode == "cache-owner-compact":
                await click(card_id, buttons["Compact now"])
                await withdrawal_and_reply(card_id, "Context compacted")
            else:
                await click(card_id, buttons["Dismiss this reminder"])
                await withdrawal_and_reply(card_id, "Cache reminder dismissed")
                await emit("second cache-owner ordinary question", 21)
                second, second_buttons = await notice("answer 2")
                assert second != card_id
                await click(card_id, buttons["Dismiss this reminder"])
                await emit("/status", 22)
                await withdrawal_and_reply(second, "Usage")
            await click(card_id, buttons["Dismiss this reminder"])
            await emit("/quit", 23)
            closing = await next_event()
            assert closing[0] == "text" and "Closing native dialogue" in closing[2], closing
            return
        if mode == "model-menu-card":
            async def emit(text, identity):
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message(text, identity)), None)

            async def receive(expected):
                kind, _, text = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "text" and expected in text.replace("\\", ""), (kind, text)
                await asyncio.sleep(.05)
                return text

            async def card(expected, labels):
                await receive(expected)
                kind, identity, buttons = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "keyboard" and set(buttons) == set(labels), (kind, buttons)
                await asyncio.sleep(.05)
                return identity, buttons

            serial = 0
            async def click(identity, token, *, thread=7, user=200):
                nonlocal serial
                serial += 1
                async def answer(text):
                    _event("telegram_menu_callback", serial=serial, text=text)
                msg = message("", identity, user)
                msg.message_thread_id = thread
                query = SimpleNamespace(id=f"menu-fixture-{serial}", from_user=SimpleNamespace(id=user),
                                        message=msg, answer=answer, data=token)
                await self.handler(SimpleNamespace(callback_query=query, effective_message=None), None)

            model_labels = ["> offline (fixture-offline)", "offline (mirror-offline)", "Back"]
            level_labels = ["off", "low", "high", "Back to models"]
            await emit("/model", 20)
            stale_id, stale = await card("Select an endpoint for new turns", model_labels)
            await emit("/log end", 21)
            await receive("Debug log")
            await click(stale_id, stale["offline (mirror-offline)"])
            await receive("This choice is no longer available")
            await emit("/model", 22)
            model_id, models = await card("Select an endpoint for new turns", model_labels)
            await click(model_id, models["offline (mirror-offline)"], user=201)
            await click(model_id, models["offline (mirror-offline)"], thread=99)
            await click(model_id, models["offline (mirror-offline)"])
            levels_id, levels = await card("Thinking level", level_labels)
            await click(model_id, models["offline (mirror-offline)"])
            await click(levels_id, levels["Back to models"])
            model_id, models = await card("Select an endpoint for new turns", model_labels)
            await click(model_id, models["offline (mirror-offline)"])
            levels_id, levels = await card("Thinking level", level_labels)
            await click(levels_id, levels["high"])
            confirm_id, confirm = await card("within 5 minutes to switch", ["Confirm switch", "Back to models"])
            await click(levels_id, levels["low"])
            await click(confirm_id, confirm["Back to models"])
            model_id, models = await card("Select an endpoint for new turns", model_labels)
            await click(confirm_id, confirm["Confirm switch"])
            await click(model_id, models["offline (mirror-offline)"])
            levels_id, levels = await card("Thinking level", level_labels)
            await click(levels_id, levels["high"])
            confirm_id, confirm = await card("within 5 minutes to switch", ["Confirm switch", "Back to models"])
            await click(confirm_id, confirm["Confirm switch"])
            await receive("Active model: mirror-offline")
            await emit("/think", 23)
            think_id, think = await card("Thinking level", ["off", "low", "> high", "Back"])
            await click(think_id, think["low"])
            await receive("Thinking level: low")
            await click(think_id, think["> high"])
            await emit("ordinary after native model menus", 24)
            await receive("answer 1")
            await emit("/quit", 25)
            await receive("Closing native dialogue.")
            return
        if mode == "reset-confirmation-card":
            async def emit(text, identity):
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message(text, identity)), None)

            async def receive(expected):
                kind, identity, text = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "text" and expected in text.replace("\\", ""), (kind, text)
                await asyncio.sleep(.05)
                return text

            async def confirmation(identity):
                await emit("/reset", identity)
                text = await receive("Reset working dialogue?")
                kind, card_id, buttons = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "keyboard" and set(buttons) == {"Confirm Reset", "Cancel"}, (kind, buttons)
                await asyncio.sleep(.05)
                return card_id, buttons, text

            serial = 0
            async def click(identity, token, *, thread=7, user=200):
                nonlocal serial
                serial += 1
                async def answer(text):
                    _event("telegram_reset_callback", serial=serial, text=text)
                msg = message("", identity, user)
                msg.message_thread_id = thread
                query = SimpleNamespace(id=f"reset-fixture-{serial}", from_user=SimpleNamespace(id=user),
                                        message=msg, answer=answer, data=token)
                await self.handler(SimpleNamespace(callback_query=query, effective_message=None), None)

            await emit("private conversation before reset", 20)
            await receive("answer 1")
            original_id, original_buttons, original_text = await confirmation(21)
            # Renewing the same textual offer must replace the old card.
            card_id, buttons, renewed_text = await confirmation(22)
            assert original_text == renewed_text
            await click(original_id, original_buttons["Confirm Reset"])
            await click(card_id + 99, buttons["Confirm Reset"])
            await click(card_id, buttons["Confirm Reset"], thread=99)
            await click(card_id, buttons["Confirm Reset"], user=201)
            await click(card_id, buttons["Cancel"])
            await receive("Reset cancelled.")
            await click(card_id, buttons["Confirm Reset"])
            await emit("private continuation after cancelled reset", 23)
            await receive("answer 2")
            stale_id, stale_buttons, _ = await confirmation(24)
            await emit("/log end", 25)
            await receive("Debug log")
            await click(stale_id, stale_buttons["Confirm Reset"])
            await receive("This choice is no longer available")
            fresh_id, fresh_buttons, _ = await confirmation(26)
            await click(fresh_id, fresh_buttons["Confirm Reset"])
            await receive("Working dialogue reset.")
            await click(fresh_id, fresh_buttons["Cancel"])
            await emit("private conversation after confirmed reset", 27)
            await receive("answer 3")
            await emit("/quit", 28)
            await receive("Closing native dialogue.")
            return
        if mode == "model-confirmation-card":
            async def emit(text, identity):
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message(text, identity)), None)

            async def receive(expected):
                kind, identity, text = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "text" and expected in text.replace("\\", ""), (kind, text)
                await asyncio.sleep(.05)
                return identity

            async def confirmation(command, identity):
                await emit(command, identity)
                await receive("within 5 minutes to switch")
                kind, card_id, buttons = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "keyboard" and set(buttons) == {"Confirm switch", "Back to models"}, (kind, buttons)
                await asyncio.sleep(.05)
                return card_id, buttons["Confirm switch"]

            serial = 0
            async def click(identity, token, *, thread=7, user=200):
                nonlocal serial
                serial += 1
                async def answer(text):
                    _event("telegram_model_callback", serial=serial, text=text)
                    if serial == 6:
                        raise TimeoutError("lost callback answer after native admission")
                msg = message("", identity, user)
                msg.message_thread_id = thread
                query = SimpleNamespace(id=f"model-fixture-{serial}", from_user=SimpleNamespace(id=user),
                                        message=msg, answer=answer, data=token)
                await self.handler(SimpleNamespace(callback_query=query, effective_message=None), None)

            old_id, old_token = await confirmation("/model mirror-offline low", 20)
            # The physical card still exists, but the domain draft was
            # retired by a different actual human control.
            await emit("/log end", 21)
            await receive("Debug log")
            await click(old_id, old_token)
            await receive("This choice is no longer available")
            card_id, token = await confirmation("/model mirror-offline high", 22)
            await click(old_id, old_token)
            await click(card_id + 99, token)
            await click(card_id, token, thread=99)
            await click(card_id, token, user=201)
            await click(card_id, token)
            await receive("Active model: mirror-offline")
            await click(card_id, token)
            await emit("ordinary after exact card confirmation", 23)
            await receive("answer 1")
            await emit("/quit", 24)
            await receive("Closing native dialogue.")
            return
        if mode in ("control-panel-card", "cache-panel-card"):
            async def emit(text, identity):
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message(text, identity)), None)

            async def receive(expected):
                kind, identity, text = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "text" and expected in text.replace("\\", ""), (kind, text)

            async def card(expected, labels):
                await receive(expected)
                kind, identity, buttons = await asyncio.wait_for(self.cards.get(), 10)
                assert kind == "keyboard" and list(buttons) == labels, (kind, buttons)
                await asyncio.sleep(.05)
                return identity, buttons

            serial = 0

            async def click(card_id, data, *, user=200, thread=7):
                nonlocal serial
                serial += 1
                async def answered(text):
                    _event("telegram_panel_callback", text=text)
                target = message("", card_id, user)
                target.message_thread_id = thread
                await self.handler(SimpleNamespace(callback_query=SimpleNamespace(
                    id=f"panel-{serial}", from_user=SimpleNamespace(id=user), message=target, answer=answered, data=data)), None)
                await asyncio.sleep(.06)

            labels = ["Pal Status", "Interrupt", "Log", "Compact", "Reset Memory", "Think", "Model", "Refresh LLM", "Memory proposals"]
            if mode == "cache-panel-card":
                labels.append("Cache Policy")
            await emit("/control", 20)
            identity, buttons = await card("Pal Control Panel", labels)
            await click(identity + 100, buttons["Pal Status"])
            await click(identity, buttons["Pal Status"], user=201)
            await click(identity, buttons["Pal Status"], thread=99)
            await click(identity, buttons["Pal Status"] + "x")
            await click(identity, buttons["Pal Status"])
            await receive("Pal status")
            await click(identity, buttons["Pal Status"])
            await emit("/control", 21)
            identity, buttons = await card("Pal Control Panel", labels)
            await click(identity, buttons["Model"])
            active = "> offline (fixture-offline)"
            identity, buttons = await card("Select an endpoint for new turns", [active, "Back"])
            await click(identity, buttons[active])
            identity, buttons = await card("Thinking level", ["> off", "low", "high", "Back to models"])
            await click(identity, buttons["Back to models"])
            identity, buttons = await card("Select an endpoint for new turns", [active, "Back"])
            await click(identity, buttons["Back"])
            identity, buttons = await card("Pal Control Panel", labels)
            if mode == "cache-panel-card":
                await click(identity, buttons["Cache Policy"])
                identity, buttons = await card("Cache policy", ["> reminder", "keep-alive", "Back"])
                await click(identity, buttons["keep-alive"])
                identity, buttons = await card("Cache policy", ["reminder", "> keep-alive", "Back"])
                await click(identity, buttons["reminder"])
                identity, buttons = await card("Cache policy", ["> reminder", "keep-alive", "Back"])
                await click(identity, buttons["Back"])
                identity, buttons = await card("Pal Control Panel", labels)
            await click(identity, buttons["Think"])
            identity, buttons = await card("Thinking level", ["> off", "low", "high", "Back"])
            await click(identity, buttons["Back"])
            identity, buttons = await card("Pal Control Panel", labels)
            await click(identity, buttons["Log"])
            log = ["Start logging", "> Stop logging", "Back"]
            identity, buttons = await card("Debug log", log)
            await click(identity, buttons["Back"])
            identity, buttons = await card("Pal Control Panel", labels)
            await click(identity, buttons["Log"])
            identity, buttons = await card("Debug log", log)
            await click(identity, buttons["Start logging"])
            await receive("Debug log")
            await emit("/log", 22)
            identity, buttons = await card("Debug log", ["> Start logging", "Stop logging", "Back"])
            await click(identity, buttons["Stop logging"])
            await receive("Debug log")
            await emit("/control", 23)
            identity, buttons = await card("Pal Control Panel", labels)
            await click(identity, buttons["Reset Memory"])
            reset_id, reset = await card("Reset", ["Confirm Reset", "Cancel"])
            await click(reset_id, reset["Cancel"])
            await receive("Reset cancelled.")
            await emit("ordinary after control panel", 24)
            await receive("answer 1")
            await emit("/quit", 25)
            await receive("Closing native dialogue.")
            return
        if mode == "model-controls":
            sequence = (
                ("/control", "Pal Control Panel"),
                ("/model", "Select an endpoint for new turns"),
                ("/think", "Thinking level"),
                ("/model mirror-offline", "Thinking level"),
                ("/model mirror-offline low", "within 5 minutes to switch"),
                ("/confirm", "Active model: mirror-offline"),
                ("/think high", "Thinking level: high"),
                ("/status", "Pal status"),
                ("ordinary after changing settings", "answer 1"),
                ("/status", "Logical requests"),
                ("/quit", "Closing native dialogue."),
            )
            for identity, (command, expected) in enumerate(sequence, 20):
                await self.handler(SimpleNamespace(callback_query=None, effective_message=message(command, identity)), None)
                kind, _, text = await asyncio.wait_for(self.cards.get(), 10)
                # The physical SDK sees MarkdownV2-escaped text.
                if kind != "text" or expected not in text.replace("\\", ""):
                    _event("telegram_fixture_mismatch", command=command, text=text)
                    await self.handler(SimpleNamespace(callback_query=None, effective_message=message("/quit", 99)), None)
                    return
                if command in ("/control", "/model", "/think", "/model mirror-offline"):
                    kind, _, buttons = await asyncio.wait_for(self.cards.get(), 10)
                    assert kind == "keyboard" and buttons
                if command == "/model mirror-offline low":
                    kind, _, buttons = await asyncio.wait_for(self.cards.get(), 10)
                    assert kind == "keyboard" and "Confirm switch" in buttons
                await asyncio.sleep(.05)
            return
        first = message("Native Telegram ordinary fixture", 11)
        if mode in ("image", "image-no-vision"):
            first.text = "/caption is ordinary image text"
            first.photo = [SimpleNamespace(file_id="offline-image", file_size=3)]
        elif mode == "document":
            first.caption, first.text = first.text, None
            first.document = SimpleNamespace(file_id="offline-document", file_name="notes.md", mime_type="text/markdown")
        elif mode == "attachment-refused":
            first.document = SimpleNamespace(file_id="offline-document", mime_type="application/pdf")
        for item in (first, message("/status", 12), message("/quit", 13)):
            await self.handler(SimpleNamespace(callback_query=None, effective_message=item), None)

    async def _review(self, mode, message):
        serial = 0

        async def emit(item):
            await self.handler(SimpleNamespace(callback_query=None, effective_message=item), None)

        async def card(kind):
            found = await asyncio.wait_for(self.cards.get(), 10)
            assert found[0] == kind, found
            await asyncio.sleep(.08)
            return found[1:]

        async def click(identity, token, *, user=200, thread=7):
            nonlocal serial
            serial += 1
            async def answer(text):
                _event("telegram_review_callback", serial=serial, text=text)
            msg = message("", identity, user=user)
            msg.message_thread_id = thread
            query = SimpleNamespace(id=f"fixture-callback-{serial}", from_user=SimpleNamespace(id=user),
                                    message=msg, answer=answer, data=token)
            await self.handler(SimpleNamespace(callback_query=query), None)

        await emit(message("/memory_review", 20))
        identity, buttons = await card("keyboard")
        await click(identity + 99, buttons["Reject"])
        await click(identity, buttons["Reject"], thread=99)
        await click(identity, buttons["Reject"], user=201)
        if mode == "review-edit":
            await click(identity, buttons["Edit"])
            old_id, old_token = identity, buttons["Reject"]
            identity, buttons = await card("keyboard")
            await click(old_id, old_token)
            await click(identity, buttons["Title"])
            identity, buttons = await card("keyboard")
            prompt, text = await card("prompt")
            wrong = message("must not persist", 21, user=201)
            wrong.reply_to_message = SimpleNamespace(message_id=prompt, text=text)
            await emit(wrong)
            correction = message("Human edited title", 22)
            correction.reply_to_message = SimpleNamespace(message_id=prompt, text=text)
            await emit(correction)
            identity, buttons = await card("keyboard")
            stale = message("stale correction", 23)
            stale.reply_to_message = SimpleNamespace(message_id=prompt, text=text)
            await emit(stale)
        await click(identity, buttons["Reject"])
        identity, buttons = await card("keyboard")
        await click(identity, buttons["Finish without saving"])
        await card("resolve")
        await emit(message("ordinary after Memory review", 30))
        await emit(message("/quit", 31))

    async def stop(self):
        self.running = False
        if self.task is not None:
            self.task.cancel()
            try:
                await self.task
            except asyncio.CancelledError:
                pass

    async def shutdown(self):
        _event("telegram_shutdown")
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "cleanup-failure":
            raise OSError("offline cleanup refusal")


class ApplicationBuilder:
    def token(self, token):
        assert token == "offline-fixture-bot-token"
        return self

    def concurrent_updates(self, value):
        return self

    def request(self, value):
        return self

    def get_updates_request(self, value):
        return self

    def build(self):
        return App()
