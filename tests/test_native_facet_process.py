"""Exercise the installed Portal process owner independently of the Python supervisor."""
import asyncio
import errno
import hashlib
import os
import sys

import pytest

from pal.execution.facet_process import installed_process, run_local, _receive
from pal.execution.shell_exec import ShellExecTool
from tests.test_native_facet_logical import logical_image  # noqa: F401


@pytest.mark.parametrize("args", [
    {"cmd": "printf 'ok'; printf 'diagnostic' >&2; exit 3"},
    {"cmd": "printf '\\377'; printf '\\000' >&2"},
    {"cmd": "exit 0"},
    {"cmd": "exit 127"},
    {"cmd": "cat", "stdin": "甲\x00乙\n" * 30000},
    {"cmd": "cat"},
    {"cmd": "pwd", "timeout_ms": 999999},
    {"cmd": "true", "target": 2},
    {"cmd": "true", "stdin": 1},
    {"cmd": "   "},
    {"cmd": "printf partial; printf err >&2; sleep 3", "timeout_ms": 250},
])
def test_process_matches_reference(logical_image, tmp_path, args):
    request = dict(args, cwd=str(tmp_path))
    expected = ShellExecTool(output_root=tmp_path).invoke(request)
    result = asyncio.run(run_local(installed_process(), request))
    assert result == expected


def test_process_admission_is_single_use(logical_image, tmp_path):
    factory = installed_process()
    command = (("/bin/sh", "-c", "true"), "", 1000, None)
    owner = factory(str(tmp_path))
    with pytest.raises(TypeError):
        owner.start(((), "", True, None))
    assert owner.start((("/bin/sh", "-c", "bad\0command"), "", 1000, None)) == errno.EINVAL
    assert owner.start(command) == errno.EALREADY
    owner = factory(str(tmp_path))
    assert owner.start(command) == 0
    assert owner.start(command) == errno.EALREADY
    receipt = asyncio.run(_receive(owner))
    assert receipt[:6] == (0, True, 0, False, False, False)
    assert owner.poll(0)[2][0] == errno.EINVAL
    assert not list(tmp_path.iterdir())


def test_process_missing_cwd_does_not_start(logical_image, tmp_path):
    request = {"cmd": "printf unused", "cwd": str(tmp_path / "missing")}
    result = asyncio.run(run_local(installed_process(), request))
    assert result == ShellExecTool(output_root=tmp_path).invoke(request)


def test_process_releases_worker_while_child_is_running(logical_image, tmp_path):
    async def run():
        factory = installed_process()
        # More outstanding processes than the default libuv worker count.
        tasks = [asyncio.create_task(run_local(factory, {
            "cmd": f"touch ready-{i}; while test ! -f release; do sleep .02; done; printf {i}",
            "cwd": str(tmp_path), "timeout_ms": 8000,
        })) for i in range(7)]
        try:
            async with asyncio.timeout(4):
                while len(list(tmp_path.glob("ready-*"))) != len(tasks):
                    await asyncio.sleep(.01)
                result = await run_local(factory, {"cmd": "printf live", "cwd": str(tmp_path)})
                assert result.structured["stdout"] == "live"
        finally:
            (tmp_path / "release").touch()
            results = await asyncio.gather(*tasks)
        assert [item.structured["stdout"] for item in results] == list(map(str, range(7)))

    asyncio.run(run())


def test_process_cancellation_reaps_group_and_does_not_repeat(logical_image, tmp_path):
    async def run():
        factory = installed_process()
        pid = tmp_path / "child"
        command = "sleep 30 & echo $! >descendant; echo $$ >child; wait"
        task = asyncio.create_task(run_local(factory, {"cmd": command, "cwd": str(tmp_path)}))
        async with asyncio.timeout(5):
            while not pid.exists() or not pid.read_text().strip():
                await asyncio.sleep(.01)
            task.cancel()
            with pytest.raises(asyncio.CancelledError):
                await task
        with pytest.raises(ProcessLookupError):
            os.kill(int(pid.read_text()), 0)
        from tests.test_shell_exec import _wait_for_process_exit
        _wait_for_process_exit(int((tmp_path / "descendant").read_text()))
        assert pid.read_text().count("\n") == 1

    asyncio.run(run())


@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="checks inherited descriptors via Linux procfs")
def test_process_does_not_inherit_open_parent_fds(logical_image, tmp_path):
    with (tmp_path / "private").open("wb") as private:
        os.set_inheritable(private.fileno(), True)
        command = f"test ! -e /proc/self/fd/{private.fileno()} && printf closed"
        result = asyncio.run(run_local(installed_process(), {"cmd": command}))
    assert result.structured["stdout_sha256"] == hashlib.sha256(b"closed").hexdigest()

@pytest.mark.parametrize("method", ["shell", "file_read", "file_write", "file_edit"])
def test_mounted_sync_entry_rejects_before_any_effect(method):
    from pal.execution.native_tools import _NativeExecutionProvider
    from pal.execution.tool_facade import ToolRejectedError

    provider = _NativeExecutionProvider(runtime=None)
    with pytest.raises(ToolRejectedError, match="asynchronous dispatch"):
        getattr(provider, method)(None)
