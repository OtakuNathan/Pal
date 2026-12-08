"""Run ordinary manual dialogue through the independently pinned Python core.

Only the test's private runtime, synthetic local endpoint and explicit
human inputs are used. No tool calls or plugin installation.
"""
from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
import signal
import sys
from uuid import uuid4
from urllib.parse import urlsplit


def provision(root: Path, url: str) -> None:
    target = urlsplit(url)
    assert (target.scheme, target.hostname, target.path) == ("http", "127.0.0.1", "/v1")
    assert target.port and not target.username and not target.password and not target.query and not target.fragment
    from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
    from pal.wizard import WizardService

    runtime = WizardService().provision_stub_runtime(root)
    try:
        repository = LLMEndpointRepository()
        for endpoint in repository.list_enabled():
            endpoint.enabled = False
            endpoint.save()
        repository.upsert(
            endpoint_id="fixture-offline", provider="fixture", model_id="offline",
            display_name="Offline fixture", wire_shape="openai_completion",
            transport="http", base_url=url, auth_kind="api_key_ref",
            credential_ref="PAL_DIALOGUE_ORACLE_KEY", context_window=65536,
            max_output_tokens=64, thinking_levels_blob=["off", "low", "high"],
            default_thinking_level="off", supports_tools=False, supports_streaming=False,
            supports_vision=False, input_modalities_blob=["text"], output_modalities_blob=["text"],
            priority=0, enabled=True, capabilities_blob={"prompt_cache": {"enabled": False}},
        )
        settings = RuntimeSettingRepository()
        settings.set_active_llm_endpoint_id("fixture-offline")
        settings.set_think_level("fixture-offline", "off")
    finally:
        runtime.database.close()


async def dialogue(root: Path, lines: list[str]) -> dict:
    from pal.bootstrap import compose_runtime
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.runtime_app import PalRuntimeApp
    from pal.tty.session import SocketSession
    from pal.wizard import WizardService

    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(root)
    handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                             database=provisioned.database)
    app = PalRuntimeApp(handle)
    task = asyncio.create_task(app.run())
    session = None
    complete = False
    results = []
    try:
        async with asyncio.timeout(20):
            while not (root / "pal.sock").is_socket():
                if task.done():
                    task.result()
                await asyncio.sleep(.02)
        reader, writer = await asyncio.open_unix_connection(str(root / "pal.sock"))
        session = SocketSession(reader, writer, read_socket_message, lambda: str(uuid4()))
        for line in lines:
            request = await session.send(line)
            async with asyncio.timeout(20):
                frames = [frame async for frame in session.stream_response(request)]
                while handle.core.state.active_turns:
                    if task.done():
                        task.result()
                    await asyncio.sleep(.01)
            assert not any(frame.get("type") in {"error", "llm_error"} for frame in frames), frames
            results.append(frames)
        complete = True
    finally:
        if session is not None:
            await session.aclose()
        if not task.done():
            if complete:
                # Only this private oracle subprocess; use its real normal
                # shutdown path to persist the actual old-core checkpoint.
                os.kill(os.getpid(), signal.SIGTERM)
            else:
                task.cancel()
        try:
            await asyncio.wait_for(asyncio.shield(task), 25)
        except asyncio.CancelledError:
            if complete:
                raise
    assert app.last_checkpoint_status == "l1_saved", app.last_checkpoint_error
    return {"frames": results, "checkpoint": app.last_checkpoint_status}


def main() -> None:
    import pal
    legacy_source = Path(os.environ["PAL_ORACLE_LEGACY_ROOT"]).resolve() / "src"
    assert Path(pal.__file__).resolve().is_relative_to(legacy_source), pal.__file__
    mode, root, *args = sys.argv[1:]
    if mode == "prepare":
        provision(Path(root), args[0])
    else:
        assert mode == "dialogue" and not args
        lines = json.load(sys.stdin)
        assert lines in (["first private question", "/think high", "second private question"],
                         ["third private question"])
        result = asyncio.run(dialogue(Path(root), lines))
        print("PAL_ORACLE_RESULT=" + json.dumps(result))


if __name__ == "__main__":
    main()
