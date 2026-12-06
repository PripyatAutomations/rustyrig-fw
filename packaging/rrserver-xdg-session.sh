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
log="$state/rrserver-session.log"
pidfile="$state/rrserver-session.pid"
interactive=false
if [ -t 1 ]; then interactive=true; fi
exec 9>"$lock"
if ! flock -n 9; then
    if [ "$interactive" = true ]; then
        printf 'rrserver session is already running. Log: %s\n' "$log"
        [ ! -f "$log" ] || exec tail -n 30 -F "$log"
    fi
    exit 0
fi
cd /var/lib/rustyrig
if [ "$interactive" = false ]; then
    # XDG autostart must not spawn a terminal or keep a log follower alive.
    printf '%s\n' "$$" > "$pidfile"
    exec /usr/bin/rrserver -f /etc/rustyrig/rrserver.cfg >> "$log" 2>&1
fi

# Manual invocation: make the log easy to discover and follow it live.
# Keep the server attached to this invocation: Ctrl-C stops both processes.
printf 'Starting rrserver in this desktop session\nLog: %s\nPress Ctrl-C to stop rrserver.\n' "$log"
/usr/bin/rrserver -f /etc/rustyrig/rrserver.cfg >> "$log" 2>&1 &
server_pid=$!
printf '%s\n' "$server_pid" > "$pidfile"
cleanup() {
    trap - 0 1 2 15
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
    rm -f -- "$pidfile"
}
trap cleanup 0
trap 'exit 130' 2
trap 'exit 143' 15
trap 'exit 129' 1
# GNU tail --pid exits when the server stops, including on startup failure.
tail -n 30 --pid="$server_pid" -f "$log"
