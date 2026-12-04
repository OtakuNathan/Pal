"""The actual live model library refuses an image from the other JSON ABI."""
from pathlib import Path
import os

import pytest

from tests.test_native_live_bridge import native_module  # noqa: F401
from pal.llm.native_model_service import NativeEndpointConfig, NativeModelHost, NativeModelMountError, RegistryCode


def test_actual_live_model_rejects_incompatible_image_before_prepare(native_module):
    root = os.environ.get("PAL_NATIVE_INCOMPATIBLE_IMAGE_ROOT")
    if not root:
        pytest.skip("set PAL_NATIVE_INCOMPATIBLE_IMAGE_ROOT to an opposite-mode model image build")
    if not getattr(native_module, "MODEL_NOEXCEPT_ENABLED", False):
        pytest.skip("exception-disabled live model host required")
    host = NativeModelHost(native_module, image_root=Path(root))
    try:
        with pytest.raises(NativeModelMountError) as refused:
            host.mount(NativeEndpointConfig("offline", "model", "http://127.0.0.1:1/v1",
                                            "openai_completion", "abi", direct=True))
        assert refused.value.code is RegistryCode.ABI_MISMATCH
        assert host.shutdown()
    finally:
        host.close()


def test_model_assembly_is_required_and_mismatch_preserves_current_binding(native_module):
    """Real model+shape image composition; no direct-shape retry on refusal."""
    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("native model service required")
    from dataclasses import replace

    host = NativeModelHost(native_module)
    config = NativeEndpointConfig("offline", "model", "http://127.0.0.1:1/v1",
                                  "openai_response", "assembly-test", direct=True)
    try:
        host.mount(config)
        # This is a valid .so, but exports the shape ABI, not the model ABI.
        with pytest.raises(NativeModelMountError) as refused:
            host.mount(replace(config, model_assembly="openai_response"))
        assert refused.value.code == RegistryCode.ENTRY_MISSING
        with pytest.raises(NativeModelMountError) as missing:
            host.mount(replace(config, model_assembly="nonexistent_assembly"))
        assert missing.value.code == RegistryCode.INVALID_PATH
        with pytest.raises(NativeModelMountError) as refused:
            host.mount(replace(config, common_strategy="default_assembly"))
        assert refused.value.code == RegistryCode.ENTRY_MISSING
        with pytest.raises(NativeModelMountError) as missing:
            host.mount(replace(config, common_strategy="nonexistent_strategy"))
        assert missing.value.code == RegistryCode.INVALID_PATH
        # The previous valid binding has not been retired.
        host.mount(config)
        assert host.shutdown()
    finally:
        host.close()
