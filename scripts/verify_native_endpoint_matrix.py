#!/usr/bin/env python3
"""Opt-in strict model-service audit against a read-only endpoint catalogue.

Every HTTP endpoint is mounted onto an ephemeral loopback server and every
subscription endpoint uses the closed exact-host TLS fixture. No live secret
value or credential reference is loaded, no provider request leaves loopback.
Run with test dependencies and the coherent native build on PYTHONPATH.
"""
import argparse
import asyncio
import json
import sqlite3
import tempfile
import threading
import traceback
from dataclasses import replace
from pathlib import Path
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
import pytest
import _pal_native_resident as native
from pal.llm.contracts import collect_generation
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.ir import LLMRequestIR, LLMMessageIR, GenerationPolicyIR, MessageRole, PromptRegionIR, TextPartIR, WireShape
from pal.llm.runtime import LLMRuntime, EndpointResolver
from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.transport import DirectEndpointTransport
from pal.llm.secret_store import EncryptedFileSecretStore
from tests.test_model_switch import Settings
from tests.test_native_subscription_access_loopback import ClosedFixture, REF, seed
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--runtime-root', required=True, type=Path)
args = parser.parse_args()
with sqlite3.connect((args.runtime_root.resolve() / 'pal.sqlite3').as_uri() + '?mode=ro', uri=True) as db:
    db.row_factory = sqlite3.Row
    columns = 'endpoint_id, provider, model_id, display_name, wire_shape, transport, base_url, auth_kind, context_window, max_output_tokens, thinking_levels_blob, default_thinking_level, supports_tools, supports_streaming, supports_vision, input_modalities_blob, output_modalities_blob, priority, enabled, capabilities_blob, notes'
    rows = [dict(row) for row in db.execute(f'SELECT {columns} FROM llm_endpoints WHERE enabled=1 ORDER BY provider, model_id')]
for row in rows:
    for field in ('capabilities_blob', 'thinking_levels_blob', 'input_modalities_blob', 'output_modalities_blob'):
        row[field] = json.loads(row[field])
    for field in ('enabled', 'supports_streaming', 'supports_tools', 'supports_vision'):
        row[field] = bool(row[field])
    row['credential_ref'] = f'{REF.service}:{REF.account}' if row['auth_kind'] == 'oauth' else 'PAL_FINAL_MATRIX_FIXTURE_KEY'
current = None
seen = []

def make_events(shape, model):
    if shape == WireShape.OPENAI_RESPONSE:
        initial = {'id': 'fixture', 'model': model, 'status': 'in_progress', 'output': []}
        final = {**initial, 'status': 'completed', 'output': [{'type': 'message', 'id': 'answer', 'role': 'assistant', 'status': 'completed', 'content': [{'type': 'output_text', 'text': 'ok'}]}], 'usage': {'input_tokens': 20, 'output_tokens': 3, 'input_tokens_details': {'cached_tokens': 0}}}
        return [{'type': 'response.created', 'sequence_number': 1, 'response': initial}, {'type': 'response.completed', 'sequence_number': 2, 'response': final}]
    if shape == WireShape.OPENAI_COMPLETION:
        return [{'id': 'fixture', 'model': model, 'choices': [{'index': 0, 'delta': {'role': 'assistant', 'content': 'ok'}, 'finish_reason': None}]}, {'id': 'fixture', 'model': model, 'choices': [{'index': 0, 'delta': {}, 'finish_reason': 'stop'}], 'usage': {'prompt_tokens': 20, 'completion_tokens': 3, 'prompt_tokens_details': {'cached_tokens': 0}}}, '[DONE]']
    if shape == WireShape.ANTHROPIC_MESSAGES:
        first = {'id': 'fixture', 'model': model, 'type': 'message', 'role': 'assistant', 'content': [], 'usage': {'input_tokens': 20, 'output_tokens': 0, 'cache_read_input_tokens': 0, 'cache_creation_input_tokens': 0}}
        return [{'type': 'message_start', 'sequence_number': 1, 'message': first}, {'type': 'content_block_start', 'sequence_number': 2, 'index': 0, 'content_block': {'type': 'text', 'text': ''}}, {'type': 'content_block_delta', 'sequence_number': 3, 'index': 0, 'delta': {'type': 'text_delta', 'text': 'ok'}}, {'type': 'content_block_stop', 'sequence_number': 4, 'index': 0}, {'type': 'message_delta', 'sequence_number': 5, 'delta': {'stop_reason': 'end_turn'}, 'usage': {'output_tokens': 3}}, {'type': 'message_stop', 'sequence_number': 6}]
    initial = {'id': 'fixture', 'model': model, 'status': 'in_progress'}
    final = {**initial, 'status': 'completed', 'steps': [{'type': 'model_output', 'id': 'answer', 'content': [{'type': 'text', 'text': 'ok'}]}], 'usage': {'total_input_tokens': 20, 'total_output_tokens': 3}}
    return [{'event_type': 'interaction.created', 'sequence_number': 1, 'interaction': initial}, {'event_type': 'step.start', 'sequence_number': 2, 'index': 0, 'step': {'type': 'model_output', 'id': 'answer'}}, {'event_type': 'step.delta', 'sequence_number': 3, 'index': 0, 'delta': {'type': 'text', 'text': 'ok'}}, {'event_type': 'step.stop', 'sequence_number': 4, 'index': 0}, {'event_type': 'interaction.completed', 'sequence_number': 5, 'interaction': final}]

class Handler(BaseHTTPRequestHandler):

    def log_message(self, *_):
        pass

    def do_POST(self):
        assert current is not None
        raw = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        seen.append((self.path, raw))
        assert self.headers.get('Authorization') == 'Bearer synthetic-key' or self.headers.get('x-api-key') == 'synthetic-key' or self.headers.get('x-goog-api-key') == 'synthetic-key'
        if self.path.endswith('/input_tokens') or self.path.endswith('/count_tokens') or 'countTokens' in self.path:
            body = json.dumps({'input_tokens': 20, 'totalTokens': 20}).encode()
            kind = 'application/json'
        else:
            events = make_events(WireShape(current.wire_shape), current.model_id)
            body = ''.join(('data: ' + (value if isinstance(value, str) else json.dumps(value)) + '\n\n' for value in events)).encode()
            kind = 'text/event-stream'
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
results = []
try:
    for row in rows:
        spec = LLMEndpointSpec.from_value(row)
        current = spec
        seen.clear()
        fixture = None
        runtime = None
        host = None
        with tempfile.TemporaryDirectory(prefix='pal-final-config-fixture-') as tmp, pytest.MonkeyPatch.context() as patch:
            root = Path(tmp)
            try:
                host = NativeModelHost(native)
                if spec.auth_kind == 'oauth':
                    fixture = ClosedFixture(root)
                    seed(EncryptedFileSecretStore(root / 'secrets.json'))
                host.configure_secrets(root)
                patch.setenv('PAL_FINAL_MATRIX_FIXTURE_KEY', 'synthetic-key')
                if fixture is not None:
                    fixture.install(patch, host)
                else:
                    patch.setenv('no_proxy', '127.0.0.1')
                    patch.setenv('NO_PROXY', '127.0.0.1')
                    mount = host.prepare_endpoint_plan
                    patch.setattr(host, 'prepare_endpoint_plan', lambda config: mount(replace(config, base_url=f'http://127.0.0.1:{server.server_port}/v1', direct=True)))

                def forbidden(*args, **kwargs):
                    raise AssertionError('portable provider path')
                invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=forbidden), native_model_host=host, native_model_auto=True, native_model_required=True, native_projection_bridge=NativeProjectionBridge(host, direct=True))
                runtime = LLMRuntime(EndpointResolver(endpoints=(spec,)), Settings(spec.endpoint_id), endpoint_invoker=invoker)
                request = LLMRequestIR((LLMMessageIR(MessageRole.SYSTEM, (TextPartIR('stable fixture'),), message_id='system', prompt_region=PromptRegionIR.STABLE_SYSTEM), LLMMessageIR(MessageRole.USER, (TextPartIR('fixture question'),), message_id='user', prompt_region=PromptRegionIR.ACTIVE_INPUT)), (), GenerationPolicyIR(128), logical_scope_id='pal:resident', metadata={'turn_id': 'fixture', 'continuity_id': 'fixture'})
                assert invoker.native_direct_for(spec)
                out = asyncio.run(collect_generation(runtime.generate(request))).response
                assert out.finish_reason.value in ('stop', 'tool_calls'), (out.finish_reason, out.text)
                assert out.message.native_response_pin is not None
                if fixture is None:
                    assert out.text == 'ok', out.text
                    assert len(seen) >= 1
                else:
                    assert len(fixture.messages) == 1 and out.provider_generation_id == 'fixture-1'
                print('PASS', spec.provider, spec.model_id, spec.wire_shape, flush=True)
                results.append(True)
            except Exception as exc:
                print('FAIL', spec.provider, spec.model_id, type(exc).__name__, str(exc)[:180], flush=True)
                traceback.print_exc()
                results.append(False)
            finally:
                if runtime is not None:
                    runtime.close()
                elif host is not None:
                    host.close()
                if fixture is not None:
                    fixture.close()
finally:
    server.shutdown()
    server.server_close()
    thread.join(2)
print(f'STRICT LOCAL ENDPOINT MATRIX: {sum(results)}/{len(rows)}')
assert len(results) == len(rows) and all(results)
