#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Select the single owner of rrserver's persistent state and listener.
# Called by postinst after bootstrap/identity permission repair.
set -eu
[ "$(id -u)" = 0 ] || { echo "rrserver-session-setup requires root" >&2; exit 1; }
mode=${1:-}
username=${2:-}
[ "$mode" = desktop ] || [ "$mode" = system ] || {
    echo "Usage: rrserver-session-setup desktop USER|system" >&2; exit 1;
}
owner=rustyrig
group=rustyrig
home=
uid=
if [ "$mode" = desktop ]; then
    case "$username" in ""|root|rustyrig|*[!a-zA-Z0-9_.-]*|-*)
        echo "Select an existing non-system login user, not root/rustyrig" >&2; exit 1 ;;
    esac
    entry=$(getent passwd "$username") || { echo "User not found: $username" >&2; exit 1; }
    uid=$(printf '%s\n' "$entry" | cut -d: -f3)
    home=$(printf '%s\n' "$entry" | cut -d: -f6)
    case "$uid" in ""|*[!0-9]*) exit 1 ;; esac
    [ "$uid" -ge 1000 ] && [ -n "$home" ] && [ -d "$home" ] || {
        echo "Desktop mode requires a regular user with an existing home directory" >&2; exit 1;
    }
    owner=$username
fi
state=/etc/rustyrig/rrserver.run-mode
old_mode=system
old_user=
if [ -f "$state" ]; then
    read -r old_mode old_user < "$state" || true
fi
# Stop both old owners before any permission changes. Never race two
# listeners or allow a stale user manager to write the database.
stop_user() {
    user=$1
    [ -n "$user" ] || return 0
    useruid=$(id -u "$user" 2>/dev/null) || return 0
    if [ -S "/run/user/$useruid/bus" ]; then
        runuser -u "$user" -- env XDG_RUNTIME_DIR="/run/user/$useruid" \
            DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$useruid/bus" \
            systemctl --user stop rrserver-session.service 2>/dev/null || true
    fi
}
if [ "$old_mode" = desktop ]; then stop_user "$old_user"; fi
if [ -d /run/systemd/system ]; then
    systemctl stop rustyrig-server.service 2>/dev/null || true
    if [ "$mode" = desktop ]; then
        # Never enable a per-user listener while a boot-time service can
        # start concurrently on the same port and persistent database.
        if ! systemctl disable --now rustyrig-server.service; then
            echo "Cannot disable system rrserver; refusing desktop activation" >&2
            exit 1
        fi
    fi
fi
if [ "$old_mode" = desktop ] && [ -n "$old_user" ]; then
    old_home=$(getent passwd "$old_user" | cut -d: -f6 || true)
    if [ -n "$old_home" ]; then
        rm -f -- "$old_home/.config/systemd/user/default.target.wants/rrserver-session.service"
    fi
fi
# Protect the same database and cryptographic node identity across mode
# switches. Never copy or regenerate either; the old instance is stopped.
for directory in /var/lib/rustyrig/db /var/lib/rustyrig/identity \
                 /var/lib/rustyrig/recordings \
                 /var/log/rustyrig /var/run/rustyrig; do
    [ -d "$directory" ] || continue
    [ ! -L "$directory" ] || { echo "Refusing symlink: $directory" >&2; exit 1; }
    chown -R "$owner:$group" "$directory"
done
chown "$owner:$group" /var/lib/rustyrig
chmod 0755 /var/lib/rustyrig
chmod 0700 /var/lib/rustyrig/identity
for secret in server-ed25519.pem tls-key.pem; do
    [ ! -f "/var/lib/rustyrig/identity/$secret" ] ||
       chmod 0600 "/var/lib/rustyrig/identity/$secret"
done
mkdir -p /etc/rustyrig
printf '%s %s\n' "$mode" "$username" > "$state"
chmod 0644 "$state"
if [ "$mode" = desktop ]; then
    unit=/usr/lib/systemd/user/rrserver-session.service
    [ -r "$unit" ] || { echo "Missing desktop service: $unit" >&2; exit 1; }
    wants="$home/.config/systemd/user/default.target.wants"
    install -d -m 0700 -o "$owner" -g "$(id -gn "$owner")" "$wants"
    ln -s "$unit" "$wants/rrserver-session.service"
    chown -h "$owner:$(id -gn "$owner")" "$wants/rrserver-session.service"
    if [ -S "/run/user/$uid/bus" ]; then
        runuser -u "$owner" -- env XDG_RUNTIME_DIR="/run/user/$uid" \
            DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$uid/bus" \
            systemctl --user daemon-reload || true
        runuser -u "$owner" -- env XDG_RUNTIME_DIR="/run/user/$uid" \
            DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$uid/bus" \
            systemctl --user start rrserver-session.service || true
    fi
    echo "rrserver: desktop service enabled for $owner (starts on login)."
else
    if [ -d /run/systemd/system ]; then
        systemctl daemon-reload || true
        systemctl enable rustyrig-server.service 2>/dev/null || true
        systemctl start rustyrig-server.service || true
    fi
    echo "rrserver: dedicated rustyrig system service selected."
fi
