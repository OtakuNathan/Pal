import http.client
import json
import os
import socket
import sqlite3
import subprocess
import time
from pathlib import Path
import pytest
from tests.isolated_demo.developer.test_native_bundle_deployment import provider, compact_gate
from tests.isolated_demo.developer.test_telegram_cpp import _exercise


def call(port, op, body=None, tenant='pal', auth=None):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=6)
    key = auth or tenant
    headers = {'Authorization': 'Bearer ' + key[0] * 32}
    if op == 'webhook':
        headers = {'X-Telegram-Bot-Api-Secret-Token': key[-1] * 32}
    c.request('GET' if body is None else 'POST', f'/telegram-relay/v1/{tenant}/{op}',
              None if body is None else json.dumps(body), headers)
    return c.getresponse()


@pytest.fixture
def relay(tmp_path):
    binary = os.getenv('PAL_TELEGRAM_RELAY')
    if not binary:
        pytest.skip('set PAL_TELEGRAM_RELAY')
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    config = tmp_path / 'bots.json'
    config.write_text(json.dumps({k: dict(bot=b, consumer=k[0]*32, secret=k[-1]*32)
                                 for k,b in [('pal','765'), ('other','766')]}))
    children = []

    def start():
        if children:
            children[-1].terminate()
            assert children[-1].wait(5) == 0
        children.append(subprocess.Popen([Path(binary).resolve(), config, '127.0.0.1', str(port)], cwd=tmp_path))
        for _ in range(150):
            try:
                if call(port, 'events', auth='other').status == 403:
                    return
            except ConnectionError:
                time.sleep(.02)
        pytest.fail('relay unavailable')
    try:
        start()
        yield port, start
    finally:
        if children[-1].poll() is None:
            children[-1].terminate()
            assert children[-1].wait(5) == 0


def read(stream):
    assert stream.status == 200
    while line := stream.readline():
        if line.startswith(b'data: '):
            return json.loads(line[6:])
    pytest.fail('missing SSE event')


def test_replay(relay,tmp_path):
    port, restart = relay
    row = dict(update_id=909, message={'text':'你好'})
    assert call(port,'webhook',row,auth='other').status == 403
    for tenant in ['pal','other','pal']:
        assert call(port,'webhook',row,tenant).status == 204
    s = call(port,'events')
    old = read(s)
    assert call(port,'events').status == 409
    restart()
    s = call(port,'events')
    current = read(s)
    assert current['receipt'] != old['receipt']
    assert current['update'] == row
    assert call(port,'ack',dict(old,result='accepted')).status == 409
    other = call(port,'events',tenant='other')
    assert read(other)['bot'] == '766'
    assert call(port,'ack',dict(current,result='accepted'),'other').status == 409
    assert call(port,'ack',dict(current,result='accepted')).status == 204
    assert call(port,'webhook',row).status == 204
    assert call(port,'webhook',dict(update_id=1)).status == 204
    assert read(s)['update']['update_id'] == 1
    with sqlite3.connect(tmp_path/'pal.db') as db:
        assert db.execute('select body from q where uid=909').fetchall()==[(None,)]


@pytest.mark.parametrize('mode',['text','photo','document','panel','approve','deny','display','rich'])
def test_relay_sidecar(relay,tmp_path,provider,mode,request):
    _exercise(tmp_path,provider,mode,request,relay_port=relay[0])


@pytest.mark.parametrize('provider', ['cache_notice'], indirect=True)
def test_relay_early_selection(relay, tmp_path, provider, request):
    _exercise(tmp_path, provider, 'cache_early_click', request, relay_port=relay[0])


@pytest.mark.parametrize('record',['hold','accepted'])
def test_crash_receipt(relay, tmp_path, provider, request, record):
    state = tmp_path/'runtime/sidecars/channel.telegram'
    state.mkdir(parents=True,mode=0o700)
    state.parent.parent.chmod(0o700)
    state.parent.chmod(0o700)
    (state/'receipt-765').write_text('1-788 '+record+'\n')
    assert call(relay[0],'webhook',dict(update_id=788,message={
        "message_id":400,"chat":{"id":100},"from":{"id":200},"text":"do not replay"
    })).status == 204
    _exercise(tmp_path,provider,'text',request,relay_port=relay[0])
    with sqlite3.connect(tmp_path/'pal.db') as db:
        assert db.execute('select held,body is null from q where uid=788').fetchone()==(
            int(record=='hold'),int(record=='accepted'))


def test_unwritable(relay,tmp_path):
    with sqlite3.connect(tmp_path/'pal.db') as db:
        db.execute('BEGIN IMMEDIATE')
        assert call(relay[0],'webhook',dict(update_id=10)).status==503
    assert call(relay[0],'webhook',dict(update_id=10)).status==204


def test_offline_provider_upgrade(tmp_path):
    from pal.packages.service import PackageService
    source = tmp_path/'source'
    source.mkdir()
    (source/'provider.toml').write_text('provider_id="telegram"\nversion="0.5.0"\n')
    (source/'sidecar').touch(mode=0o755)
    roster = tmp_path/'config/native_tool_providers.json'
    roster.parent.mkdir()
    settings = dict(channels={'telegram':dict(on_request={'artifact.ingest.v1':'artifact'})})
    roster.write_text(json.dumps(settings))
    PackageService(tmp_path).install_native_telegram(source)
    settings['channels']['telegram']['launcher']='native'
    assert json.loads(roster.read_text()) == settings
    assert os.access(tmp_path/'channel/providers/telegram/sidecar',os.X_OK)
