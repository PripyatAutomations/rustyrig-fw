#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Launched by XDG desktop autostart (Devuan, SysVinit, OpenRC, etc.).
# The desktop session supplies DBUS_SESSION_BUS_ADDRESS and Pulse environment.
set -eu
[ -r /etc/rustyrig/rrserver.run-mode ] || exit 0
read -r mode username < /etc/rustyrig/rrserver.run-mode || exit 0
[ "$mode" = desktop ] && [ "$username" = "$(id -un)" ] || exit 0
# Never create a competing listener when a system init service owns rrserver.
if [ -r /run/rustyrig/rrserver.pid ]; then
    pid=$(cat /run/rustyrig/rrserver.pid 2>/dev/null || true)
    case "$pid" in ''|*[!0-9]*) ;; *) kill -0 "$pid" 2>/dev/null && exit 0 ;; esac
fi
# XDG autostart is invoked with desktop session variables already set.
# Keep logs in the user's XDG state directory and prevent duplicate sessions.
state=${XDG_STATE_HOME:-"$HOME/.local/state"}/rustyrig
mkdir -p "$state"
chmod 0700 "$state"
lock="$state/rrserver-session.lock"
command -v flock >/dev/null 2>&1 || {
    echo "rrserver desktop startup requires util-linux flock" >&2
    exit 1
}
exec 9>"$lock"
flock -n 9 || exit 0
printf '%s\n' "$" > "$state/rrserver-session.pid"
cd /var/lib/rustyrig
exec /usr/bin/rrserver -f /etc/rustyrig/rrserver.cfg >> "$state/rrserver-session.log" 2>&1
