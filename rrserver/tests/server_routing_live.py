"""Live WebSocket regression: server audio graph and fwdsp inventory dispatch.

Both messages use talk.cmd=admin but are *actions*, not database table
queries. Run against an isolated loopback-only rrserver with its own DB.
"""
import json
import os
from pathlib import Path
import socket
import sqlite3
import ssl
import subprocess
import tempfile
import time

from ws_helpers import TEST_ACLS, WebSocket, test_password_hash

ROOT = Path(__file__).resolve().parents[2]


def login(client, username):
    client.send({"msg": {"type": "auth"}, "auth": {"cmd": "login", "user": username}})
    challenge = client.until(lambda m: m.get("auth", {}).get("cmd") == "challenge")["auth"]
    client.send({"msg": {"type": "auth"}, "auth": {
        "cmd": "pass", "user": username, "pass": "test-password",
        "method": challenge["method"], "token": challenge["token"]}})
    client.until(lambda m: m.get("auth", {}).get("cmd") == "authorized")


def action(client, name, data=""):
    client.send({"msg": {"type": "talk"}, "talk": {
        "cmd": "admin", "action": name, "data": data}})


def result(client, target, action_name):
    wire = client.until(lambda m:
        m.get("talk", {}).get("cmd") == "admin"
        and m.get("talk", {}).get("target") == target
        and m.get("talk", {}).get("action") == action_name)
    return json.loads(wire["talk"]["data"])


with tempfile.TemporaryDirectory(prefix="rr-server-routing-") as temporary:
    work = Path(temporary)
    identity = work / "identity"
    identity.mkdir(mode=0o700)
    cert, key = identity / "cert.pem", identity / "key.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048",
        "-nodes", "-keyout", str(key), "-out", str(cert), "-days", "1",
        "-sha256", "-subj", "/CN=route.mesh.test",
        "-addext", "subjectAltName=DNS:route.mesh.test,DNS:localhost,IP:127.0.0.1"],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    key.chmod(0o600)
    tls = ssl.create_default_context(cafile=str(cert))
    database = work / "master.db"
    with sqlite3.connect(database) as db:
        db.executescript((ROOT / "sql/sqlite.master.sql").read_text())
        for uid, name, privs in [
            (1, "VIEWER", "view,chat"),
            (2, "OWNER", "owner,admin,view,chat"),
        ]:
            db.execute("INSERT INTO users(uid,name,enabled,password,maxsessions,permissions) "
                       "VALUES(?,?,1,?,3,?)",
                       (uid, name, test_password_hash(), privs))
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    config = work / "rrserver.cfg"
    config.write_text(f"""[general]
station.name=routetest
domain=mesh.test
path.identity={identity}
net.http.tls-cert={cert}
net.http.tls-key={key}
rig.instances=rig0
rig.default=rig0
path.db.master={database}
path.modules={ROOT}/bin
log.file=-
log.level=*:info
net.http.bind=127.0.0.1
net.http.tls-port={port}
net.http.tls-enabled=true
links.native.bind=127.0.0.1
net.http.www-root={ROOT}/www
net.http.ua-bans={work}/absent-ua-bans
net.mqtt.enabled=false
net.mqtt-client.enabled=false
atu.max=0
chat.replay-lines=0
[rig:rig0]
backend=internal
vfos=A
audio.source=none
audio.sink=none
[callsign-lookup]
enabled=false
""" + TEST_ACLS)
    env = dict(os.environ, LD_LIBRARY_PATH=str(ROOT) + (
        ":" + os.environ["LD_LIBRARY_PATH"]
        if os.environ.get("LD_LIBRARY_PATH") else ""))
    clients = []
    with (work / "server.log").open("w") as output:
        process = subprocess.Popen([str(ROOT / "bin/rrserver"), "-f", str(config)],
                                   cwd=ROOT, env=env, stdout=output,
                                   stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 10
            while True:
                if process.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError((work / "server.log").read_text())
                try:
                    viewer = WebSocket(port, tls)
                    clients.append(viewer)
                    break
                except ConnectionRefusedError:
                    time.sleep(0.05)
            login(viewer, "VIEWER")
            action(viewer, "audio-routing-get")
            snapshot = result(viewer, "server-audio-routing", "snapshot")
            assert int(snapshot["revision"]) >= 0, snapshot
            assert "[audio-routing]" in snapshot["data"], snapshot
            assert snapshot["writable"] == "false", snapshot
            # A real rig result accompanies the graph snapshot, rather than
            # the unrelated 'users' table that the old dispatch returned.
            rig = result(viewer, "server-audio-routing", "rig")
            assert rig["alias"] == "rig0", rig
            action(viewer, "pipeline-inventory")
            inventory = result(viewer, "server-pipelines", "end")
            assert int(inventory["count"]) >= 0, inventory
            owner = WebSocket(port, tls)
            clients.append(owner)
            login(owner, "OWNER")
            action(owner, "routing-get")
            control = result(owner, "server-routing", "snapshot")
            assert int(control["revision"]) >= 0, control
            assert "[control]" in control["data"], control
            action(owner, "audio-routing-get")
            editable = result(owner, "server-audio-routing", "snapshot")
            assert editable["writable"] == "true", editable
            print("PASS: live admin action dispatch, PCM snapshot, rig rows, fwdsp inventory, owner control graph")
        except Exception:
            print((work / "server.log").read_text())
            raise
        finally:
            for client in clients:
                client.socket.close()
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
