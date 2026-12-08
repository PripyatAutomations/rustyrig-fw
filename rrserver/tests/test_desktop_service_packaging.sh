#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/../.."
sh -n packaging/rrserver-session-setup.sh
sh -n packaging/rrserver.rc
sh -n packaging/rrserver-xdg-session.sh
sh -n debian/rustyrig-server.config
sh -n debian/rustyrig-server.postinst
sh -n debian/rustyrig-client.postinst
python3 - <<'PY'
from pathlib import Path

unit = Path('packaging/rrserver-session.service').read_text()
setup = Path('packaging/rrserver-session-setup.sh').read_text()
server = Path('debian/rustyrig-server.postinst').read_text()
client = Path('debian/rustyrig-client.postinst').read_text()
control = Path('debian/control').read_text()
rules = Path('debian/rules').read_text()
tmpfiles = Path('packaging/rustyrig.tmpfiles').read_text()
templates = Path('debian/rustyrig-server.templates').read_text()

assert 'User=rustyrig' not in unit
assert 'systemd --user' not in unit  # systemd's user manager supplies the login credentials
assert 'DBUS_SESSION_BUS_ADDRESS=unix:path=%t/bus' in unit
assert 'ExecStart=/usr/bin/rrserver -f /etc/rustyrig/rrserver.cfg' in unit
assert 'WantedBy=default.target' in unit
assert 'systemctl disable --now rustyrig-server.service' in setup
assert 'update-rc.d rrserver disable' in setup
assert 'install -m755 packaging/rrserver.rc debian/rustyrig-server.rrserver.init' in rules
assert 'dh_installinit -p rustyrig-server --name=rrserver --no-enable --no-start --no-stop-on-upgrade' in rules
assert not Path('debian/rustyrig-server.rrserver.init').is_symlink()
assert not Path('debian/rustyrig-server.rrserver.init').exists()
# The init hook must preserve the canonical executable script and remove
# its temporary input on success/failure. Exercise the actual Make recipe
# with an isolated mock rather than invoking system service management.
import subprocess, tempfile, os
recipe = rules.split('override_dh_installinit:\n', 1)[1].split('override_dh_installsystemd:', 1)[0]
with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    (root/'packaging').mkdir()
    (root/'debian').mkdir()
    (root/'bin').mkdir()
    script = Path('packaging/rrserver.rc').read_bytes()
    (root/'packaging/rrserver.rc').write_bytes(script)
    (root/'Makefile').write_text('override_dh_installinit:\n'+recipe)
    mock = root/'bin/dh_installinit'
    mock.write_text('#!/bin/sh\nset -eu\ntest ! -L debian/rustyrig-server.rrserver.init\ntest -x debian/rustyrig-server.rrserver.init\ncmp packaging/rrserver.rc debian/rustyrig-server.rrserver.init\ntest "$*" = "-p rustyrig-server --name=rrserver --no-enable --no-start --no-stop-on-upgrade"\nexit "${MOCK_EXIT:-0}"\n')
    mock.chmod(0o755)
    env = dict(os.environ, PATH=str(root/'bin')+':'+os.environ['PATH'])
    target = ['make', 'override_dh_installinit', 'RR_BUILD_SERVER=yes']
    for code in ('0', '1'):
        # Reproduce the old broken symlink without following it.
        (root/'debian/rustyrig-server.rrserver.init').symlink_to('missing-target')
        result = subprocess.run(target, cwd=root, env=dict(env, MOCK_EXIT=code), check=False)
        assert (result.returncode == 0) == (code == '0')
        assert not os.path.lexists(root/'debian/rustyrig-server.rrserver.init')
        assert (root/'packaging/rrserver.rc').read_bytes() == script
assert '[ -f /etc/init.d/rrserver ]' in setup
assert 'Provides:          rrserver' in Path('packaging/rrserver.rc').read_text()
assert '/etc/init.d/rrserver stop' in setup
assert 'packaging/rrserver-xdg-session.sh' in rules
assert 'packaging/rrserver-session.desktop' in rules
assert 'ln -sfn "$entry" "$autostart/rrserver-session.desktop"' in setup
assert 'if [ "$interactive" = false ]; then' in Path('packaging/rrserver-xdg-session.sh').read_text()
assert 'tail -n 30 --pid="$server_pid" -f "$log"' in Path('packaging/rrserver-xdg-session.sh').read_text()
assert 'printf \'%s\\n\' "$server_pid" > "$pidfile"' in Path('packaging/rrserver-xdg-session.sh').read_text()
assert '[ -d /run/systemd/system ]' in setup
assert 'systemctl --user start rrserver-session.service' in setup
assert 'chmod 0700 /var/lib/rustyrig/identity' in setup
assert 'rrserver.run-mode' in server and 'rrserver.run-mode' in client
assert 'Template: rustyrig-server/run-mode' in templates
assert 'Template: rustyrig-server/desktop-user' in templates
assert 'packaging/rrserver-session.service' in rules
assert 'packaging/rrserver-session-setup.sh' in rules
for path in ('/var/lib/rustyrig', '/var/lib/rustyrig/db',
             '/var/lib/rustyrig/recordings', '/var/log/rustyrig'):
    assert f'd {path} - - - -' in tmpfiles

for stanza in control.split('\nPackage: '):
    fields = set()
    for line in stanza.splitlines():
        if not line or line[0].isspace() or ':' not in line:
            continue
        key, _ = line.split(':', 1)
        if not key.replace('-', '').isalnum():
            continue
        assert key not in fields, f'duplicate Debian field {key}'
        fields.add(key)
print('PASS: desktop user service packaging, shell syntax and Debian control stanzas')
PY
