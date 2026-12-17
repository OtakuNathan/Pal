"""The default backend works with native imports unavailable, even on native CI."""
import os
from pathlib import Path
import subprocess
import sys


def test_builtin_shell_without_native_dependency():
    script = '''
import asyncio, importlib.abc, sys
class NoNative(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname.startswith(('_pal_shell_', 'pal_shell_worker', 'pal_shell_remote', 'pal_shell_native')):
            raise ModuleNotFoundError(fullname)
sys.meta_path.insert(0, NoNative())
from pal.core.main_context import MainContext
from pal.execution import register_with_core
from pal.execution.backend import build_execution_runtime
from pal.shared.tool_protocol import new_tool_call
async def main():
    runtime = build_execution_runtime()
    context = MainContext(execution_runtime=runtime)
    try:
        context.publish_module_capabilities(register_with_core(context))
        record = runtime.registry_generation.record_for_alias('run_shell')
        assert {'target', 'stdin', 'tty', 'wait_ms', 'sudo'} <= record.input_schema['properties'].keys()
        assert 'manage_shell_session' not in runtime.registry_generation.indirect_aliases
        result = await runtime.execute_tool_async(new_tool_call(name='run_shell', args={'cmd': 'cat', 'target': 0, 'stdin': 'standalone'}), turn_id='test')
        assert result.ok and 'standalone' in result.text, result.text
        for option in ('tty', 'sudo'):
            refused = await runtime.execute_tool_async(new_tool_call(name='run_shell', args={'cmd': 'true', option: True}), turn_id='test')
            assert not refused.ok and 'pal-shell-native' in refused.text, refused.text
        assert not any(k.startswith('pal_shell_native') for k in sys.modules)
    finally:
        runtime.shutdown()
asyncio.run(main())
'''
    # A stale pre-plugin switch must not implicitly activate optional code.
    env = dict(os.environ, PAL_SHELL_BACKEND='native')
    env['PYTHONPATH'] = str(Path(__file__).resolve().parents[1] / 'python')
    completed = subprocess.run([sys.executable, '-c', script], env=env, capture_output=True, text=True, timeout=30)
    assert completed.returncode == 0, completed.stderr
