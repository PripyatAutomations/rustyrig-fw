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


with tempfile.TemporaryDirectory(prefix="rr-server-routing-") as temporary:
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
audio.playback-devices=speaker.alpha;speaker.beta;speaker.gamma
audio.playback-device=speaker.alpha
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
            # A server-owned, read-only audio catalog must be queryable
            # through the same admin transport used by SrvRouting Add.
            # Headless CI can legitimately report no installed audio module.
            action(owner, "audio-devices-list")
            result(owner, "audio-devices", "begin")
            catalog = result(owner, "audio-devices", "end")
            assert int(catalog["count"]) >= 0, catalog
            assert "complete" in catalog, catalog
            action(owner, "audio-devices-rescan")
            result(owner, "audio-devices", "begin")
            rescanned = result(owner, "audio-devices", "end")
            assert int(rescanned["count"]) >= 0, rescanned
            assert "complete" in rescanned, rescanned
            # Persist a physical card choice independently of rig streams.
            # The test runs without a Pulse daemon or actual sound hardware.
            action(owner, "audio-card-configure",
                   "1|output:analog-surround-51+input:analog-stereo",
                   "alsa_card.usb-Test_RustyRig")
            card_saved = result(owner, "audio-devices", "configured")
            assert card_saved["name"] == "alsa_card.usb-Test_RustyRig"
            assert card_saved["selected"] == "true"
            assert card_saved["restart_required"] == "true"
            with sqlite3.connect(database) as db:
                card = db.execute(
                    "SELECT selected,profile FROM server_audio_cards "
                    "WHERE card_name=?", ("alsa_card.usb-Test_RustyRig",)
                ).fetchone()
                assert card == (
                    1, "output:analog-surround-51+input:analog-stereo"), card
            action(owner, "audio-routing-get")
            snapshot = result(owner, "server-audio-routing", "snapshot")
            assert int(snapshot["revision"]) >= 0, snapshot
            assert "[audio-routing]" in snapshot["data"], snapshot
            assert snapshot["writable"] == "true", snapshot
            # A real rig result accompanies the graph snapshot, rather than
            # the unrelated 'users' table that the old dispatch returned.
            rig = result(owner, "server-audio-routing", "rig")
            assert rig["alias"] == "rig0", rig
            selected = [result(owner, "server-audio-routing",
                               "selected-device") for _ in range(3)]
            assert [row["name"] for row in selected] == [
                "speaker.alpha", "speaker.beta", "speaker.gamma"], selected
            assert [row["primary"] for row in selected] == [
                "true", "false", "false"], selected
            assert all(row["direction"] == "playback" for row in selected)
            # A mapped SrvRouting tab subscribes once. The server pushes
            # lightweight runtime state instead of making the client poll
            # the full graph; leaving the tab explicitly unsubscribes.
            action(owner, "audio-routing-subscribe", "5")
            live = result(owner, "server-audio-routing", "status-rig")
            assert live["id"] == rig["id"], live
            assert live["capture_runtime"] in ("ready", "opening", "failed", "unwired"), live
            assert live["playback_runtime"] in ("ready", "opening", "failed", "unwired"), live
            action(owner, "audio-routing-unsubscribe")
            # Exercise the real Add Rig GTK path through the top-level
            # admin dispatcher. Previously it silently fell through to
            # the generic table command and never returned backend-staged.
            # Unknown-to-the-dialog rig settings must survive a backend edit.
            with sqlite3.connect(database) as db:
                db.execute("INSERT OR REPLACE INTO server_rig_backend_settings(alias,key,value)"
                           " VALUES(?,?,?)", ("rig0", "audio.rx.per-vfo", "true"))
            action(owner, "rig-backend-stage",
                   "[backend]\nalias=rig0\ntype=internal\nvfos=A\ntx_enabled=false\n"
                   "name=Updated test rig\nreconnect_interval=45\nstate_interval=12\n"
                   "hamlib_timeout=350\nrx_independent=true\naudio_per_vfo=false\n"
                   "audio_backend=alsa\naudio_rate=44100\naudio_mode=generated\n")
            staged = result(owner, "server-audio-routing", "backend-staged")
            assert staged["alias"] == "rig0" and staged["type"] == "internal", staged
            with sqlite3.connect(database) as db:
                saved_fields = dict(db.execute(
                    "SELECT key,value FROM server_rig_backend_settings WHERE alias='rig0'"))
            for key, value in {
                    "name": "Updated test rig", "reconnect-interval": "45",
                    "state-interval": "12", "hamlib.timeout-ms": "350",
                    "rx-independent-tuning": "true", "audio.per-vfo": "false",
                    "audio.device-backend": "alsa", "audio.rate": "44100",
                    "audio.pipeline-mode": "generated", "audio.rx.per-vfo": "true"}.items():
                assert saved_fields.get(key) == value, (key, saved_fields)
            action(owner, "audio-routing-get")
            refreshed = result(owner, "server-audio-routing", "snapshot")
            refreshed_rig = result(owner, "server-audio-routing", "rig")
            assert refreshed_rig["rig_name"] == "Updated test rig", refreshed_rig
            assert refreshed_rig["audio_backend"] == "alsa", refreshed_rig
            assert refreshed_rig["reconnect_interval"] == "45", refreshed_rig
            # A refused staging request must send a typed failure so GTK
            # can replace 'awaiting server response' with a reason.
            action(owner, "rig-backend-stage",
                   "[backend]\nalias=rig0\ntype=unsupported\nvfos=A\n")
            rejected_stage = result(owner, "server-audio-routing", "backend-failed")
            assert "Invalid backend" in rejected_stage["message"], rejected_stage
            owner.until(lambda m: m.get("msg", {}).get("type") == "error")
            # A genuinely NEW rig must become available without restarting
            # rrserver, with an isolated page and default RX/TX/PTT wiring.
            # No ALSA/Pulse device is required to create these graph nodes.
            action(owner, "rig-backend-stage",
                   "[backend]\nalias=rig1\ntype=internal\nvfos=A\ntx_enabled=false\n")
            hot = result(owner, "server-audio-routing", "backend-staged")
            assert hot["alias"] == "rig1" and hot["new_rig"] == "true", hot
            assert hot["live"] == "true" and hot["restart_required"] == "false", hot
            assert hot["media_ready"] == "true", hot
            # New chains share the existing default page; page IDs are not
            # equal to rig counts. A separate page is optional.
            assert hot["graph_ready"] == "true" and int(hot["page"]) >= 1, hot
            # Confirm the newly registered channels can be discovered over
            # the real media protocol (not only the admin result booleans).
            owner.send({"msg": {"type": "media"}, "media": {"cmd": "list"}})
            rx = owner.until(lambda m:
                m.get("media", {}).get("cmd") == "available"
                and m["media"].get("rig-uuid") == hot["id"]
                and str(m["media"].get("dir")) == "0")
            tx = owner.until(lambda m:
                m.get("media", {}).get("cmd") == "available"
                and m["media"].get("rig-uuid") == hot["id"]
                and str(m["media"].get("dir")) == "1")
            assert rx["media"]["chan-uuid"] != tx["media"]["chan-uuid"]
            action(owner, "audio-routing-get")
            provisioned = result(owner, "server-audio-routing", "snapshot")
            assert hot["id"] in provisioned["data"], provisioned
            assert "rig1.backend" in provisioned["data"], provisioned
            assert "rig1.control.ptt" not in provisioned["data"], provisioned
            assert "RX / TX / PTT default chain" in provisioned["data"], provisioned
            new_catalog = [result(owner, "server-audio-routing", "rig")
                           for _ in range(2)]
            assert {entry["alias"] for entry in new_catalog} == {"rig0", "rig1"}, new_catalog
            action(owner, "pipeline-inventory")
            inventory = result(owner, "server-pipelines", "end")
            assert int(inventory["count"]) >= 0, inventory
            action(owner, "routing-get")
            control = result(owner, "server-routing", "snapshot")
            assert int(control["revision"]) >= 0, control
            assert "[control]" in control["data"], control
            action(owner, "audio-routing-get")
            editable = result(owner, "server-audio-routing", "snapshot")
            assert editable["writable"] == "true", editable

            # Commit an actual PCM gain change via the same revision-checked
            # action used by GTK. No physical TX or sound device is active.
            base_revision = int(editable["revision"])
            original = editable["data"]
            assert "remote_gain_percent=100" in original, original
            changed = original.replace(
                "remote_gain_percent=100", "remote_gain_percent=75", 1)
            # A newly supported source can branch to the existing HQ sink
            # without manufacturing a second transport or claiming PTT.
            assert "aux_to_playback=false" in changed, changed
            changed = changed.replace(
                "aux_to_playback=false", "aux_to_playback=true", 1)
            # Individual worker overrides can be saved even before a
            # modem attaches. The server applies them when it appears.
            changed += (f"\n[modem.0]\nrig_uuid={rig['id']}\n"
                        "name=test-fwdsp\nnetwork=false\nplayback=true\n")
            # A named RTL-SDR's layout is independent, without changing PCM.
            changed += (f"\n[modem.1]\nrig_uuid={rig['id']}\n"
                        "name=sdr.rtl0\nnetwork=false\nplayback=false\n"
                        "inherit_routing=true\nx=1750.5\ny=620.25\n")
            # An unwired physical card persists without opening hardware.
            # One fwdsp worker per connected card, never per catalog entry.
            changed += ("\n[sink.0]\nname=alsa_output.test_unwired\n"
                        "rate=48000\nchannels=6\nx=1280\ny=400\n")
            action(owner, "audio-routing-put", changed, str(base_revision))
            saved = result(owner, "server-audio-routing", "snapshot")
            assert int(saved["revision"]) == base_revision + 1, saved
            assert "aux_to_playback=true" in saved["data"], saved
            assert "name=test-fwdsp" in saved["data"], saved
            assert "name=sdr.rtl0" in saved["data"], saved
            assert "inherit_routing=true" in saved["data"], saved
            assert "x=1750.5" in saved["data"], saved
            assert "y=620.25" in saved["data"], saved
            assert "name=alsa_output.test_unwired" in saved["data"], saved
            assert "remote_gain_percent=75" in saved["data"], saved

            # A stale editor must not silently overwrite the saved change.
            action(owner, "audio-routing-put", original, str(base_revision))
            rejection = owner.until(lambda m:
                m.get("msg", {}).get("type") == "error")
            assert "revision changed" in rejection.get(
                "error", {}).get("msg", "").lower(), rejection
            # Rejected writes do not send a snapshot; explicitly fetch the
            # authoritative graph and verify that the newer edit survived.
            action(owner, "audio-routing-get")
            readback = result(owner, "server-audio-routing", "snapshot")
            assert int(readback["revision"]) == base_revision + 1, readback
            assert "aux_to_playback=true" in readback["data"], readback
            assert "name=test-fwdsp" in readback["data"], readback
            assert "name=sdr.rtl0" in readback["data"], readback
            assert "inherit_routing=true" in readback["data"], readback
            assert "x=1750.5" in readback["data"], readback
            assert "y=620.25" in readback["data"], readback
            assert "name=alsa_output.test_unwired" in readback["data"], readback
            assert "remote_gain_percent=75" in readback["data"], readback
            print("PASS: live graph load, 3 sound-device inventory, saved "
                  "card profiles, codec workers, revisioned PCM save/readback "
                  "and stale edit protection")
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
