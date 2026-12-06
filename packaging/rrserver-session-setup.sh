#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Installer-selected runtime: headless system service or real desktop session.
# Supports systemd and SysVinit/Devuan; no systemctl calls on non-systemd hosts.
set -eu
[ "$(id -u)" = 0 ] || { echo "Must run as root" >&2; exit 1; }
mode=${1:-}
username=${2:-}
case "$mode" in system|desktop) ;; *) echo "Usage: $0 system|desktop [LOGIN]" >&2; exit 1 ;; esac
owner=rustyrig
home=
uid=
if [ "$mode" = desktop ]; then
    case "$username" in ""|root|rustyrig|-*|*[!a-zA-Z0-9_.-]*)
        echo "Select a regular Linux login user" >&2; exit 1 ;;
    esac
    entry=$(getent passwd "$username") || { echo "Unknown username: $username" >&2; exit 1; }
    uid=$(printf '%s\n' "$entry" | cut -d: -f3)
    home=$(printf '%s\n' "$entry" | cut -d: -f6)
    case "$uid" in ""|*[!0-9]*) exit 1 ;; esac
    [ "$uid" -ge 1000 ] && [ -d "$home" ] || {
        echo "Choose a regular login with an existing home directory" >&2; exit 1;
    }
    owner=$username
fi
is_systemd=false
if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    is_systemd=true
fi
state=/etc/rustyrig/rrserver.run-mode
old_mode=system
old_user=
if [ -r "$state" ]; then read -r old_mode old_user < "$state" || true; fi
session_env() {
    who=$1
    shift
    idnum=$(id -u "$who") || return 1
    [ -S "/run/user/$idnum/bus" ] || return 1
    runuser -u "$who" -- env XDG_RUNTIME_DIR="/run/user/$idnum" \
        DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$idnum/bus" \
        "$@"
}
# Stop only the previous owner and prevent competing use of the database,
# TLS identity, audio graph and server port.
if [ "$old_mode" = desktop ] && [ -n "$old_user" ]; then
    if [ "$is_systemd" = true ]; then
        session_env "$old_user" systemctl --user stop rrserver-session.service 2>/dev/null || true
    fi
    old_uid=$(id -u "$old_user" 2>/dev/null || true)
    if [ -n "$old_uid" ]; then
        old_home=$(getent passwd "$old_user" | cut -d: -f6 || true)
        if [ -n "$old_home" ]; then
            rm -f -- "$old_home/.config/autostart/rrserver-session.desktop"
            rm -f -- "$old_home/.config/systemd/user/default.target.wants/rrserver-session.service"
            pidfile="$old_home/.local/state/rustyrig/rrserver-session.pid"
            if [ -r "$pidfile" ]; then
                oldpid=$(cat "$pidfile" 2>/dev/null || true)
                case "$oldpid" in
                    ""|*[!0-9]*) ;;
                    *)
                        if [ -r "/proc/$oldpid/status" ] &&
                           [ "$(stat -c %u "/proc/$oldpid" 2>/dev/null || true)" = "$old_uid" ] &&
                           [ "$(readlink -f "/proc/$oldpid/exe" 2>/dev/null || true)" = /usr/bin/rrserver ]; then
                            kill "$oldpid" 2>/dev/null || true
                        fi
                        ;;
                esac
                rm -f -- "$pidfile"
            fi
        fi
    fi
fi
if [ "$is_systemd" = true ]; then
    systemctl stop rustyrig-server.service 2>/dev/null || true
else
    if [ -x /etc/init.d/rrserver ]; then
        /etc/init.d/rrserver stop 2>/dev/null || true
    fi
fi
if [ "$mode" = desktop ]; then
    if [ "$is_systemd" = true ]; then
        systemctl disable --now rustyrig-server.service || {
            echo "Could not disable system service; refusing duplicate server" >&2; exit 1;
        }
    fi
    # Upgrades from packages that omitted the SysV init script have no
    # registered rrserver service. There is nothing to disable in that case.
    # The new package installs /etc/init.d/rrserver before postinst runs.
    if [ -f /etc/init.d/rrserver ] &&
       command -v update-rc.d >/dev/null 2>&1; then
        update-rc.d rrserver disable || {
            echo "Could not disable boot-time SysV service" >&2; exit 1;
        }
    fi
fi
# Keep server identity and SQLite DB; only migrate their ownership while
# both old and new services are stopped. Never regenerate node identity.
for dir in /var/lib/rustyrig/db /var/lib/rustyrig/identity \
           /var/lib/rustyrig/recordings /var/log/rustyrig /var/run/rustyrig; do
    [ -d "$dir" ] || continue
    [ ! -L "$dir" ] || { echo "Refusing symlink $dir" >&2; exit 1; }
    chown -R "$owner:rustyrig" "$dir"
done
chown "$owner:rustyrig" /var/lib/rustyrig
chmod 0755 /var/lib/rustyrig
chmod 0700 /var/lib/rustyrig/identity
for private in server-ed25519.pem tls-key.pem; do
    [ ! -f "/var/lib/rustyrig/identity/$private" ] ||
        chmod 0600 "/var/lib/rustyrig/identity/$private"
done
mkdir -p /etc/rustyrig
printf '%s %s\n' "$mode" "$username" > "$state"
chmod 0644 "$state"
if [ "$mode" = desktop ]; then
    if [ "$is_systemd" = true ]; then
        unit=/usr/lib/systemd/user/rrserver-session.service
        [ -r "$unit" ] || { echo "Missing user service" >&2; exit 1; }
        wants="$home/.config/systemd/user/default.target.wants"
        install -d -m0700 -o "$owner" -g "$(id -gn "$owner")" "$wants"
        ln -sfn "$unit" "$wants/rrserver-session.service"
        chown -h "$owner:$(id -gn "$owner")" "$wants/rrserver-session.service"
        session_env "$owner" systemctl --user daemon-reload 2>/dev/null || true
        session_env "$owner" systemctl --user start rrserver-session.service 2>/dev/null || true
        echo "Desktop rrserver configured for $owner (systemd user session)."
    else
        entry=/usr/share/rustyrig/rrserver-session.desktop
        [ -r "$entry" ] || { echo "Missing XDG autostart entry" >&2; exit 1; }
        autostart="$home/.config/autostart"
        install -d -m0700 -o "$owner" -g "$(id -gn "$owner")" "$autostart"
        ln -sfn "$entry" "$autostart/rrserver-session.desktop"
        chown -h "$owner:$(id -gn "$owner")" "$autostart/rrserver-session.desktop"
        echo "Desktop rrserver configured for $owner (XDG autostart / Devuan)."
        echo "Log out and back in to start it inside the desktop audio session."
    fi
else
    if [ "$is_systemd" = true ]; then
        systemctl daemon-reload
        systemctl enable rustyrig-server.service
        systemctl start rustyrig-server.service
    else
        if [ ! -x /etc/init.d/rrserver ]; then
            echo "Missing /etc/init.d/rrserver; package did not install its SysV service" >&2
            exit 1
        fi
        if command -v update-rc.d >/dev/null 2>&1; then
            update-rc.d rrserver defaults
            update-rc.d rrserver enable
        fi
        /etc/init.d/rrserver start
    fi
    echo "Dedicated rustyrig system service configured."
fi
