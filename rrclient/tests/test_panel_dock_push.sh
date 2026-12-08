#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} -std=c11 -Wall -Wextra -Werror rrclient/tests/panel_dock_push.c -o "$work/panel_dock_push"
"$work/panel_dock_push"
