"""Fresh-server setup catalog and persistence regression (real TLS rrserver)."""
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


def action(client, name, data="", target=None):
    request = {"cmd": "admin", "action": name, "data": data}
    if target is not None:
        request["target"] = target
    client.send({"msg": {"type": "talk"}, "talk": request})


def result(client, target, action_name):
    # Fail at the actual protocol error rather than waiting eight seconds
    # for a success message the server has already declined to send.
    wire = client.until(lambda m:
        m.get("msg", {}).get("type") == "error"
        or (m.get("talk", {}).get("cmd") == "admin"
            and m.get("talk", {}).get("target") == target
            and m.get("talk", {}).get("action") == action_name))
    if wire.get("msg", {}).get("type") == "error":
        raise AssertionError(f"{action_name}: server rejected request: {wire}")
    return json.loads(wire["talk"]["data"])


with tempfile.TemporaryDirectory(prefix="rr-server-setup-") as temporary:
    work = Path(temporary)
    identity = work / "identity"
    identity.mkdir(mode=0o700)
    cert, key = identity / "cert.pem", identity / "key.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048",
        "-nodes", "-keyout", str(key), "-out", str(cert), "-days", "1",
        "-sha256", "-subj", "/CN=routetest.mesh.test",
        "-addext", "subjectAltName=DNS:routetest.mesh.test,DNS:localhost,IP:127.0.0.1"],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    key.chmod(0o600)
    tls = ssl.create_default_context(cafile=str(cert))
    database = work / "master.db"
    with sqlite3.connect(database) as db:
        db.executescript((ROOT / "sql/sqlite.master.sql").read_text())
        # talk.cmd=admin requires admin/owner at the WebSocket gate.
        # This checks the full protocol path using an authorized account.
        for uid, name, privs in [
            (1, "OWNER", "owner,admin,view,chat"),
            (2, "VIEWER", "view,chat"),
        ]:
            db.execute("INSERT INTO users(uid,name,enabled,password,maxsessions,permissions) "
                       "VALUES(?,?,1,?,3,?)",
                       (uid, name, test_password_hash(), privs))
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    (work / "absent-ua-bans").touch()
    config = work / "rrserver.cfg"
    config.write_text(f"""[general]
station.name=routetest
domain=mesh.test
path.identity={identity}
security.scripting.path={work}/scripts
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
# Selection inventory is shared with the client; no live sound card is
# opened in this isolated headless fixture.
atu.max=0
chat.replay-lines=0
[rig:rig0]
backend=internal
vfos=A
audio.source=src.pink
audio.sink=sink.null
[pipelines]
src.pink=audiotestsrc is-live=true wave=pink-noise samplesperbuffer=320 ! audio/x-raw,format=S16LE,rate=16000,channels=1 ! appsink name=processor-sink sync=false
sink.null=appsrc name=processor-src is-live=true format=time ! fakesink sync=false
[callsign-lookup]
enabled=false
""" + TEST_ACLS)
    env = dict(os.environ, XDG_CACHE_HOME=str(work / "cache"),
               XDG_CONFIG_HOME=str(work / "config"),
               XDG_DATA_HOME=str(work / "data"),
               LD_LIBRARY_PATH=str(ROOT) + (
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
                    owner = WebSocket(port, tls)
                    clients.append(owner)
                    break
                except ConnectionRefusedError:
                    time.sleep(0.05)
            login(owner, "OWNER")
            # The status packet is owner-only and tells the script whether
            # the stock hardware-free test rig requires setup.
            status = result(owner, "server-config-catalog", "status")
            assert str(status["setup_needed"]).lower() == "true", status

            def catalog(client):
                action(client, "server-config-catalog-get")
                rows = {}
                while True:
                    message = client.until(lambda m:
                        m.get("talk", {}).get("target") == "server-config-catalog")
                    reply = message["talk"]
                    kind = reply["action"]
                    if kind == "end":
                        return rows
                    rows.setdefault(kind, []).append(json.loads(reply["data"]))

            first = catalog(owner)
            settings = {row["key"]: row for row in first["setting"]}
            users = {row["name"]: row for row in first["user"]}
            assert set(users) == {"OWNER", "VIEWER"}
            assert str(users["OWNER"]["writable"]).lower() == "false"
            assert "password" not in users["OWNER"]
            assert first["graph"] and first["rig"]
            assert first["module"]
            old = settings["station.description"]["value"]
            new = "Setup regression station"

            def put(key, expected, value):
                action(owner, "server-config-setting-put", json.dumps(
                    {"key": key, "expected": expected, "value": value}))
                return result(owner, "server-config-catalog", "setting-result")

            def yes(row):
                return str(row["ok"]).lower() == "true"

            assert yes(put("station.description", old, new))
            assert not yes(put("station.description", old, "Stale editor"))
            assert not yes(put("station.name", "routetest", "different"))
            assert not yes(put("audio.device-rate", settings["audio.device-rate"]["value"], "12345"))
            second = catalog(owner)
            staged = {row["key"]: row for row in second["setting"]}["station.description"]
            assert staged["value"] == new and staged["active"] == old, staged
            assert str(staged["restart_required"]).lower() == "true"

            # Reuse the actual account management path. No password is
            # included in the catalog or account acknowledgment.
            action(owner, "server-config-user-add", json.dumps(
                {"name": "OPERATOR", "permissions": "view,chat", "maxsessions": "2"}))
            added = result(owner, "server-config-catalog", "user-result")
            assert yes(added) and added["name"] == "OPERATOR", added
            assert "password" not in added
            edit = {"name": "OPERATOR", "permissions": "view,chat,rx",
                    "enabled": "1", "maxsessions": "3", "expected_permissions": "view,chat",
                    "expected_enabled": "1", "expected_maxsessions": "2"}
            action(owner, "server-config-user-put", json.dumps(edit))
            edited = result(owner, "server-config-catalog", "user-result")
            assert yes(edited) and edited["permissions"] == "view,chat,rx", edited
            action(owner, "server-config-user-put", json.dumps(edit))
            assert not yes(result(owner, "server-config-catalog", "user-result"))
            edit["name"] = "OWNER"
            edit["expected_permissions"] = "owner,admin,view,chat"
            edit["expected_maxsessions"] = "3"
            action(owner, "server-config-user-put", json.dumps(edit))
            assert not yes(result(owner, "server-config-catalog", "user-result"))

            viewer = WebSocket(port, tls)
            clients.append(viewer)
            login(viewer, "VIEWER")
            action(viewer, "server-config-catalog-get")
            denied = viewer.until(lambda m: m.get("msg", {}).get("type") == "error" or
                m.get("talk", {}).get("target") == "server-config-catalog")
            assert denied.get("msg", {}).get("type") == "error", denied

            for client in clients:
                client.socket.close()
            clients.clear()
            process.terminate()
            process.wait(timeout=10)
            process = subprocess.Popen([str(ROOT / "bin/rrserver"), "-f", str(config)],
                                       cwd=ROOT, env=env, stdout=output,
                                       stderr=subprocess.STDOUT)
            deadline = time.monotonic() + 10
            while True:
                if process.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("Server did not restart")
                try:
                    owner = WebSocket(port, tls)
                    clients.append(owner)
                    break
                except ConnectionRefusedError:
                    time.sleep(0.05)
            login(owner, "OWNER")
            after = catalog(owner)
            active = {row["key"]: row for row in after["setting"]}["station.description"]
            assert active["active"] == active["value"] == new, active
            assert str(active["restart_required"]).lower() == "false"
            operator = {row["name"]: row for row in after["user"]}["OPERATOR"]
            assert operator["permissions"] == "view,chat,rx"
            assert int(operator["maxsessions"]) == 3
            print("PASS: fresh setup status, private catalog, settings CAS, account lifecycle and restart")
        except Exception:
            # Do not dump server logs: the account test generates a real
            # temporary password via the existing private notice channel.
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
