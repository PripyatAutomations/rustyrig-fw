"""Temporary receiver creation, policy, demand, deduplication and saved configuration."""
import hashlib
import json
import os
from pathlib import Path
import signal
import socket
import ssl
import sqlite3
import subprocess
import sys
import time
from ws_helpers import test_password_hash, TEST_ACLS, WebSocket
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'rrbridge/tests'))
from kiwi_fixture import KiwiFixture
work = Path(sys.argv[1])
fixture = KiwiFixture()
second = KiwiFixture()
with sqlite3.connect(work / 'master.db') as db:
    db.executescript((ROOT / 'sql/sqlite.master.sql').read_text())
    for uid, name, privs in [(1, 'LISTENER', 'rx,chat,view,websdr.listen'),
                              (2, 'CONNECTOR', 'rx,chat,view,websdr.connect'),
                              (3, 'MANAGER', 'rx,chat,view,websdr.admin')]:
        db.execute('INSERT INTO users(uid,name,enabled,password,maxsessions,permissions) VALUES(?,?,?,?,?,?)',
                   (uid, name, 1, test_password_hash(), 3, privs))
with socket.socket() as reservation:
    reservation.bind(('127.0.0.1', 0)); port = reservation.getsockname()[1]
identity = work / 'identity'
identity.mkdir(mode=0o700)
identity.chmod(0o700)
cert, key = identity / 'tls-cert.pem', identity / 'tls-key.pem'
subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes',
    '-keyout', str(key), '-out', str(cert), '-days', '1', '-sha256',
    '-subj', '/CN=websdrtest.mesh.test',
    '-addext', 'subjectAltName=DNS:websdrtest.mesh.test,DNS:localhost,IP:127.0.0.1'],
    check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
key.chmod(0o600)
tls = ssl.create_default_context(cafile=str(cert))
config = work / 'server.cfg'
config.write_text(f'''[general]
domain=mesh.test
station.name=websdrtest
rig.instances=
rig.default=configured
path.db.master={work}/master.db
path.identity={identity}
net.http.tls-cert={cert}
net.http.tls-key={key}
log.file={work}/server.log
log.level=*:info
net.http.bind=127.0.0.1
net.http.tls-bind=127.0.0.1
net.http.tls-port={port}
net.http.tls-enabled=true
net.mqtt.enabled=false
codecs.allowed=pc16
websdr.max-temporary=1
websdr.idle-timeout=2
[bridge]
instances=configured
path={ROOT}/bin/rrbridge
modules={ROOT}/bin
[bridge:configured]
driver=kiwi
host=127.0.0.1
port={fixture.port}
[fwdsp]
path={ROOT}/bin/fwdsp
subproc.max=24
pcm-hub=true
''' + TEST_ACLS)
env = dict(os.environ, LD_LIBRARY_PATH=str(ROOT))
clients = []

def login(name, optional_meta=False):
    client = WebSocket(port, tls, optional_meta=optional_meta); clients.append(client)
    client.send({'msg': {'type': 'auth'}, 'auth': {'cmd': 'login', 'user': name}})
    challenge = client.until(lambda m: m.get('auth', {}).get('cmd') == 'challenge')['auth']
    assert challenge['method'] == 'tls-password-v1', challenge
    client.send({'msg': {'type': 'auth'}, 'auth': {'cmd': 'pass', 'user': name, 'pass': 'test-password', 'method': challenge['method'], 'token': challenge['token']}})
    client.until(lambda m: m.get('auth', {}).get('cmd') == 'authorized')
    client.send({'msg': {'type': 'object'}, 'object': {'cmd': 'snapshot'}, 'request': {'id': 'initial'}})
    descriptors = []
    def snapshot_done(m):
        obj = m.get('object', {})
        if obj.get('cmd') == 'descriptor' and obj.get('type') in ('rig', 'vfo'):
            descriptors.append(obj)
        return obj.get('cmd') == 'end'
    client.until(snapshot_done)
    assert descriptors and all(('enabled' in obj) == optional_meta for obj in descriptors), descriptors
    if optional_meta:
        client.send_payload(b'{"op":"future.feature","request":{"id":"unsupported-test"}}', 1)
        error = client.until(lambda m: m.get('error', {}).get('code') == 'unsupported-operation')
        assert error.get('request', {}).get('id') == 'unsupported-test', error
    return client

def request(client, endpoint, action='connect'):
    client.send({'msg': {'type': 'bridge'}, 'bridge': {'cmd': action,
        'data': json.dumps({'request': 'test', 'driver': 'kiwi', 'url': endpoint})}})
    result = client.until(lambda m: m.get('bridge', {}).get('cmd') == 'result')
    return json.loads(result['bridge']['data'])

def run():
    process = subprocess.Popen([str(ROOT / 'bin/rrserver'), '-f', str(config)], cwd=work, env=env,
        stdout=console, stderr=subprocess.STDOUT, start_new_session=True)
    for _ in range(200):
        if process.poll() is not None: raise RuntimeError('server failed: ' + (work / 'console.log').read_text())
        try:
            probe = socket.create_connection(('127.0.0.1', port), timeout=.1); probe.close(); return process
        except OSError: time.sleep(.025)
    raise RuntimeError('server did not start')

def stop(process, signum=signal.SIGTERM, verify=False):
    # Signal only rrserver, leaving children and active clients for its
    # own teardown. Process-group SIGKILL is failure recovery only.
    console.flush()
    previous = (work / 'console.log').read_text().count('master database closed cleanly')
    if process.poll() is None:
        process.send_signal(signum)
    try:
        rc = process.wait(timeout=15)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        process.wait()
        if verify:
            raise AssertionError('rrserver failed to shut down gracefully')
        rc = process.returncode
    finally:
        for client in clients: client.socket.close()
        clients.clear()
    if verify:
        console.flush()
        assert rc == 0, (signum, rc)
        assert (work / 'console.log').read_text().count('master database closed cleanly') == previous + 1
        with sqlite3.connect(work / 'master.db') as db:
            assert db.execute('PRAGMA integrity_check').fetchone() == ('ok',)
        print(f'PASS: {signal.Signals(signum).name} orderly shutdown and SQLite integrity')

with (work / 'console.log').open('w') as console:
    process = run()
    try:
        listener = login('LISTENER'); connector = login('CONNECTOR'); manager = login('MANAGER', optional_meta=True)
        configured = f'http://127.0.0.1:{fixture.port}/'
        arbitrary = f'http://127.0.0.1:{second.port}/'
        assert not request(listener, configured)['error']
        assert 'websdr.connect' in request(listener, arbitrary)['error']
        assert 'websdr.admin' in request(connector, arbitrary, 'add')['error']
        assert request(connector, 'http://user@127.0.0.1:8073/')['error']
        # The configured receiver may start after an authorized listen request;
        # only the rejected/unconfigured endpoint must remain untouched.
        assert not second.connections, 'rejected request contacted unconfigured receiver'
        result = request(connector, arbitrary)
        assert not result['error'], result
        room = result['room']
        assert request(connector, arbitrary)['room'] == room, 'duplicate request created another rig'
        assert 'limit' in request(connector, 'http://other.invalid:8073/')['error']
        assert not second.connections, 'creating a rig connected before JOIN'
        listener.send({'msg': {'type': 'talk'}, 'talk': {'cmd': 'join', 'target': room}})
        listener.until(lambda m: 'websdr.connect' in str(m) and m.get('msg', {}).get('type') == 'error')
        connector.send({'msg': {'type': 'talk'}, 'talk': {'cmd': 'join', 'target': room}})
        connector.until(lambda m: m.get('talk', {}).get('cmd') == 'join' and m['talk'].get('room') == room)
        channel = connector.until(lambda m: m.get('media', {}).get('cmd') == 'available' and m['media'].get('room') == room)['media']
        connector.until(lambda m: m.get('property', {}).get('name') == 'online' and m['property'].get('value') is True)
        connector.send({'msg': {'type': 'media'}, 'media': {'cmd': 'subscribe', 'chan-uuid': channel['chan-uuid']}})
        connector.until(lambda m: m.get('media', {}).get('cmd') == 'subscribed')
        connector.until_frame(lambda opcode, payload: opcode == 2 and payload)

        assert second.connections
        saved = request(manager, arbitrary, 'add')
        assert not saved['error'], saved
        assert 'websdr-' in config.read_text() and '[bridge:configured]' in config.read_text()
        assert not request(listener, arbitrary)['error'], 'saved receiver not available to websdr.listen'
        connector.send({'msg': {'type': 'talk'}, 'talk': {'cmd': 'part', 'target': room}})
        connector.until(lambda m: m.get('property', {}).get('name') == 'online' and m['property'].get('value') is False)
        idle = request(connector, 'http://idle.invalid:8073/')
        assert not idle['error'], idle
        time.sleep(2.2)
        assert not request(connector, 'http://next.invalid:8073/')['error'], 'idle temporary rig did not release its slot'
        stop(process, signal.SIGTERM, verify=True)
        process = run()
        listener = login('LISTENER')
        assert not request(listener, arbitrary)['error'], 'saved config did not survive restart'
        print('PASS: configured/temporary/admin WebSDR permissions, no eager connection, endpoint validation, limits, deduplication, demand and config restart')
        stop(process, signal.SIGINT, verify=True)
    except BaseException:
        print((work / 'console.log').read_text()[-12000:], file=sys.stderr)
        if (work / 'server.log').exists(): print((work / 'server.log').read_text()[-12000:], file=sys.stderr)
        raise
    finally:
        stop(process)
        fixture.stop(); second.stop()
