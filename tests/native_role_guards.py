"""Exercise the installed Manager image or the historical development ABI."""
import os
from pathlib import Path

import pytest

from pal.bunshin import native_guards


@pytest.fixture(scope="module")
def native_module():
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if prefix:
        executable = Path(prefix).absolute() / "bin" / "pal-native"
        with pytest.MonkeyPatch.context() as patch:
            patch.setattr(native_guards, "installed_executable", lambda: executable)
            native_guards.load_role_guards.cache_clear()
            try:
                module = native_guards.load_role_guards()
                assert Path(module.__file__) == executable.parent.parent / "lib/pal-native/_pal_bunshin_guards.so"
                assert module.ROLE_CHECKPOINT_AUTH_ENABLED == 6
                assert module.ROLE_MEMORY_SOURCE_ENABLED == 1
                assert not hasattr(module, "LiveSession")
                yield module
            finally:
                native_guards.load_role_guards.cache_clear()
        return
    build = os.environ.get("PAL_NATIVE_LIVE_DIR")
    with pytest.MonkeyPatch.context() as patch:
        if build:
            patch.syspath_prepend(build)
        yield pytest.importorskip("_pal_native_resident", reason="opt-in Portal extension not built")
