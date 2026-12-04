"""Model-owned native credential binding, using only private fixtures."""
from dataclasses import replace
from concurrent.futures import ThreadPoolExecutor
import threading
import time

import pytest

from pal.llm.credentials import LLMCredentialResolver, LLMCredentialUnavailableError
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, TextPartIR, WireShape
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.native_model_service import NativeComplete, NativeEndpointConfig, NativeFailure, NativeModelError, NativeModelHost, SubmissionExtent
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from pal.llm.shapes import codec_for_shape
from pal.llm.transport import DirectEndpointTransport
from tests.test_model_switch import endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401
from tests.test_native_vision_projection import LocalImageProvider


REFERENCE = "PAL_SYNTHETIC_NATIVE_API_KEY"
REF = SecretRef(REFERENCE)
KEY_FILE = "fixture-key-file"
KEY_ENV = "fixture-key-env"


class NoPortableCredentials(LLMCredentialResolver):
    def resolve_api_key(self, endpoint):
        pytest.fail("native model may not resolve a Python credential")


def text_request():
    return LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("fixture"),)),), (), GenerationPolicyIR(128))


@pytest.mark.parametrize("shape,provider,header,prefix", [
    (WireShape.OPENAI_RESPONSE, "openai", "Authorization", "Bearer "),
    (WireShape.OPENAI_COMPLETION, "openai", "Authorization", "Bearer "),
    (WireShape.ANTHROPIC_MESSAGES, "anthropic", "x-api-key", ""),
    (WireShape.GEMINI_INTERACTIONS, "google", "x-goog-api-key", ""),
])
@pytest.mark.parametrize("use_env", [True, False])
def test_native_api_key_production_route(native_module, monkeypatch, tmp_path, shape, provider, header, prefix, use_env):
    fixture = LocalImageProvider(shape)
    host = NativeModelHost(native_module)
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    store.set_secret(REF, KEY_FILE)
    if use_env:
        monkeypatch.setenv(REFERENCE, KEY_ENV)
    else:
        monkeypatch.delenv(REFERENCE, raising=False)
    resolver = NoPortableCredentials(secret_store=store)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=resolver.resolve_api_key),
            native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    spec = endpoint("api-key", "vision", provider=provider, transport="http", wire_shape=shape.value,
                    base_url=fixture.url, credential_ref=REFERENCE, supports_streaming=False)
    request = text_request()
    try:
        host.configure_secrets(tmp_path)
        assert host.supports_api_key_access
        captured = []
        prepare = host.prepare_endpoint_plan

        def capture(config):
            captured.append(config)
            return prepare(config)

        monkeypatch.setattr(host, "prepare_endpoint_plan", capture)
        monkeypatch.setattr(invoker.transport, "frames", lambda *_a, **_k: pytest.fail("Python provider transport"))
        monkeypatch.setattr(type(codec_for_shape(shape)), "encode", lambda *_a, **_k: pytest.fail("Python provider codec"))
        assert invoker.native_direct_for(spec, request)
        assert invoker.invoke(spec, request, timeout_seconds=4)[0].message.text == "ok"
        assert captured and all(not config.headers for config in captured)
        assert all(KEY_FILE not in repr(config) and KEY_ENV not in repr(config) for config in captured)
        expected = prefix + (KEY_ENV if use_env else KEY_FILE)
        assert fixture.headers[-1][header] == expected
        # The portable resolver caches credentials until explicit refresh.
        # Native binding must do the same even when the record is replaced.
        monkeypatch.delenv(REFERENCE, raising=False)
        store.set_secret(REF, "fixture-next")
        assert invoker.invoke(spec, request, timeout_seconds=4)[0].message.text == "ok"
        assert fixture.headers[-1][header] == expected
        assert invoker.refresh_credentials()
        assert invoker.invoke(spec, request, timeout_seconds=4)[0].message.text == "ok"
        assert fixture.headers[-1][header] == prefix + "fixture-next"
        assert host.shutdown()
    finally:
        invoker.close()
        fixture.close()


def test_missing_native_api_key_is_retryable_only_after_credential_change(native_module, monkeypatch, tmp_path):
    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    monkeypatch.delenv(REFERENCE, raising=False)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=NoPortableCredentials(secret_store=store).resolve_api_key),
            native_model_host=host, native_model_auto=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    spec = endpoint("key", "vision", transport="http", base_url=fixture.url, credential_ref=REFERENCE, supports_streaming=False)
    try:
        host.configure_secrets(tmp_path)
        with pytest.raises(LLMCredentialUnavailableError) as missing:
            invoker.invoke(spec, text_request(), timeout_seconds=4)
        native = missing.value.__cause__
        assert isinstance(native, NativeModelError) and native.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert not fixture.requests
        store.set_secret(REF, KEY_FILE)
        assert invoker.invoke(spec, text_request(), timeout_seconds=4)[0].message.text == "ok"
        assert fixture.headers[-1]["Authorization"] == "Bearer " + KEY_FILE
        assert host.shutdown()
    finally:
        invoker.close()
        fixture.close()


def test_native_api_key_first_concurrent_admissions_join_file_fence(native_module, monkeypatch, tmp_path):
    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    monkeypatch.delenv(REFERENCE, raising=False)
    store.set_secret(REF, KEY_FILE)
    config = NativeEndpointConfig("key", "vision", fixture.url, "openai_response", "fixture-key-scope",
            options={"api_key_access": {"environment": REFERENCE, "service": REF.service, "account": REF.account,
                                       "header": "Authorization", "prefix": "Bearer "}}, direct=True)
    started = threading.Barrier(3)

    def call(index):
        started.wait()
        opened = host.generate("key", text_request(), f"answer-{index}", stream=False, timeout_ms=4000, config=config)
        try:
            for _ in range(100):
                result = host.next(opened.stream_id)
                if isinstance(result, (NativeComplete, NativeFailure)):
                    return result
        finally:
            host.close_stream(opened.stream_id)

    try:
        host.configure_secrets(tmp_path)
        host.mount(config)
        with ThreadPoolExecutor(max_workers=2) as executor:
            with store.transaction():
                futures = [executor.submit(call, i) for i in range(2)]
                started.wait(timeout=2)
                time.sleep(.1)
                assert not any(future.done() for future in futures)
                assert not fixture.requests
            assert all(isinstance(future.result(timeout=8), NativeComplete) for future in futures)
        assert len(fixture.requests) == 2
        assert [value["Authorization"] for value in fixture.headers] == ["Bearer " + KEY_FILE] * 2
        # A subsequent external writer is not blocked by a leaked native read.
        store.set_secret(REF, "fixture-new")
        assert host.shutdown()
    finally:
        host.close()
        fixture.close()


def test_native_api_key_count_and_compact_share_model_binding(native_module, monkeypatch, tmp_path):
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    import json

    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, self.headers.get("Authorization"),
                         json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            if self.path.endswith("/input_tokens"):
                reply = {"object": "response.input_tokens", "input_tokens": 41}
            else:
                reply = {"id": "compacted", "object": "response.compaction", "output": [
                    {"type": "compaction", "encrypted_content": "synthetic-record"}],
                    "usage": {"input_tokens": 41, "output_tokens": 3, "total_tokens": 44}}
            body = json.dumps(reply).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    store = EncryptedFileSecretStore(tmp_path / "secrets.json")
    monkeypatch.delenv(REFERENCE, raising=False)
    store.set_secret(REF, KEY_FILE)
    config = NativeEndpointConfig("key", "vision", f"http://127.0.0.1:{server.server_port}/v1", "openai_response", "fixture-key-scope",
            options={"count_input": True, "compact": True, "api_key_access": {"environment": REFERENCE, "service": REF.service, "account": REF.account,
                                       "header": "Authorization", "prefix": "Bearer "}}, direct=True)
    try:
        host.configure_secrets(tmp_path)
        host.mount(config)
        assert host.count("key", text_request(), timeout_ms=4000) == 41
        store.set_secret(REF, "fixture-other")
        compact = host.compact("key", text_request(), target=10, timeout_ms=4000)
        assert compact.output[-1]["encrypted_content"] == "synthetic-record"
        assert [row[:2] for row in seen] == [("/v1/responses/input_tokens", "Bearer " + KEY_FILE),
                                              ("/v1/responses/compact", "Bearer " + KEY_FILE)]
        assert host.shutdown()
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(2)


@pytest.mark.parametrize("invalid", ["empty", "newline", "corrupt"])
def test_native_api_key_refuses_bad_credentials_before_network(native_module, monkeypatch, tmp_path, invalid):
    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    path = tmp_path / "secrets.json"
    store = EncryptedFileSecretStore(path)
    monkeypatch.delenv(REFERENCE, raising=False)
    if invalid == "corrupt":
        store.set_secret(REF, KEY_FILE)
        path.write_text("{invalid")
    elif invalid == "newline":
        store.set_secret(REF, "fixture\ninvalid")
    else:
        store.set_secret(REF, "")
    config = NativeEndpointConfig("key", "vision", fixture.url, "openai_response", "fixture-key-scope",
            options={"api_key_access": {"environment": REFERENCE, "service": REF.service, "account": REF.account,
                                       "header": "Authorization", "prefix": "Bearer "}}, direct=True)
    try:
        host.configure_secrets(tmp_path)
        with pytest.raises(NativeModelError) as error:
            host.generate("key", text_request(), "refused", stream=False, timeout_ms=4000, config=config)
        assert error.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert "fixture" not in error.value.failure.diagnostic
        assert not fixture.requests
        assert host.shutdown()
    finally:
        host.close()
        fixture.close()


def test_native_api_key_standalone_host_joins_and_unloads(monkeypatch, tmp_path):
    import getpass
    import json
    import os
    from pathlib import Path
    import socket
    import subprocess
    from pal.llm.serde import request_to_payload

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native host driver build not supplied")
    root = Path(build)
    driver = root / "native_model_host_driver"
    if not driver.is_file():
        pytest.skip("native host driver not built")
    fixture = LocalImageProvider(WireShape.OPENAI_COMPLETION)
    monkeypatch.delenv("PAL_SYNTHETIC_HOST_KEY", raising=False)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(SecretRef("fixture"), KEY_FILE)
    command = [str(driver), "--api-key", str(root / "pal_model_openai_completion.so"), fixture.url,
               str(tmp_path), getpass.getuser(), socket.gethostname()]
    if log := os.environ.get("PAL_NATIVE_API_KEY_VALGRIND"):
        command = ["valgrind", "--leak-check=full", "--show-leak-kinds=all", "--errors-for-leak-kinds=definite,indirect,possible",
                   "--error-exitcode=99", "--log-file=" + log, *command]
    try:
        result = subprocess.run(command, input=json.dumps(request_to_payload(text_request())), text=True,
                                capture_output=True, timeout=60)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert len(fixture.requests) == 2
        assert [value["Authorization"] for value in fixture.headers] == ["Bearer " + KEY_FILE] * 2
    finally:
        fixture.close()


def test_invalid_native_api_key_shape_mount_does_not_replace_published_binding(native_module, monkeypatch, tmp_path):
    from pal.llm.native_model_service import NativeModelMountError, RegistryCode

    fixture = LocalImageProvider(WireShape.OPENAI_RESPONSE)
    host = NativeModelHost(native_module)
    monkeypatch.setenv(REFERENCE, KEY_ENV)
    config = NativeEndpointConfig("key", "vision", fixture.url, "openai_response", "fixture-key-scope",
            options={"api_key_access": {"environment": REFERENCE, "service": REF.service, "account": REF.account,
                                       "header": "Authorization", "prefix": "Bearer "}}, direct=True)
    try:
        host.configure_secrets(tmp_path)
        host.mount(config)
        malformed = replace(config, options={**config.options, "vision": "invalid"})
        with pytest.raises(NativeModelMountError) as error:
            host.mount(malformed)
        assert error.value.code is RegistryCode.BIND_REFUSED
        opened = host.generate("key", text_request(), "prior", stream=False, timeout_ms=3000)
        try:
            for _ in range(100):
                result = host.next(opened.stream_id)
                if isinstance(result, (NativeComplete, NativeFailure)):
                    break
            assert isinstance(result, NativeComplete)
        finally:
            host.close_stream(opened.stream_id)
        assert fixture.headers[-1]["Authorization"] == "Bearer " + KEY_ENV
        assert host.shutdown()
    finally:
        host.close()
        fixture.close()


@pytest.mark.parametrize("shape,assembly,options,header", [
    (WireShape.GEMINI_INTERACTIONS, "gemini_assembly", {"store": True}, "x-goog-api-key"),
    (WireShape.ANTHROPIC_MESSAGES, "deepseek_assembly", {}, "x-api-key"),
])
def test_model_specific_assembly_composes_native_key_access(native_module, monkeypatch, tmp_path, shape, assembly, options, header):
    fixture = LocalImageProvider(shape)
    host = NativeModelHost(native_module)
    monkeypatch.delenv(REFERENCE, raising=False)
    EncryptedFileSecretStore(tmp_path / "secrets.json").set_secret(REF, KEY_FILE)
    config = NativeEndpointConfig("key", "vision", fixture.url, shape.value, "fixture-key-scope",
            options={**options, "api_key_access": {"environment": REFERENCE, "service": REF.service, "account": REF.account,
                                       "header": header, "prefix": ""}}, direct=True, model_assembly=assembly)
    try:
        host.configure_secrets(tmp_path)
        opened = host.generate("key", text_request(), "answer", stream=False, timeout_ms=3000, config=config)
        try:
            for _ in range(100):
                result = host.next(opened.stream_id)
                if isinstance(result, (NativeComplete, NativeFailure)):
                    break
            assert isinstance(result, NativeComplete)
        finally:
            host.close_stream(opened.stream_id)
        assert fixture.headers[-1][header] == KEY_FILE
        assert host.shutdown()
    finally:
        host.close()
        fixture.close()
