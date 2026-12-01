from types import ModuleType

import pytest

from pal.core import native_backend


def test_portable_wheel_keeps_python_and_native_requirement_fails(monkeypatch):
    monkeypatch.setattr(native_backend, "find_spec", lambda _: None)
    def missing(_):
        raise ModuleNotFoundError("no native extension")
    monkeypatch.setattr(native_backend, "import_module", missing)
    assert not native_backend.select_native_core(None)
    assert not native_backend.select_native_core(False)
    with pytest.raises(ImportError):
        native_backend.select_native_core(True)


def test_native_wheel_defaults_to_native_and_explicit_rollback_is_independent(monkeypatch):
    module = ModuleType(native_backend.NATIVE_MODULE)
    module.CONTRACT_VERSION = native_backend.NATIVE_CONTRACT_VERSION
    monkeypatch.setattr(native_backend, "find_spec", lambda _: object())
    monkeypatch.setattr(native_backend, "import_module", lambda _: module)
    assert native_backend.select_native_core(None)
    assert native_backend.select_native_core(True)
    module.CONTRACT_VERSION += 1
    with pytest.raises(ImportError, match="expected"):
        native_backend.select_native_core(None)
    assert not native_backend.select_native_core(False)


def test_native_optional_features_are_explicit_declarations(monkeypatch):
    module = ModuleType(native_backend.NATIVE_MODULE)
    module.CONTRACT_VERSION = native_backend.NATIVE_CONTRACT_VERSION
    monkeypatch.setattr(native_backend, "import_module", lambda _: module)
    assert native_backend.load_native_features() == native_backend.NativeFeatures(False, False)
    module.HTTP_ENABLED = 1
    assert native_backend.load_native_features() == native_backend.NativeFeatures(True, False)
    module.WS_ENABLED = 1
    assert native_backend.load_native_features() == native_backend.NativeFeatures(True, True)
