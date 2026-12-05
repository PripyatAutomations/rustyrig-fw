#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -Werror -Iinc \
   rrclient/tests/rack_voltage.c -lm -o "$work/rack-voltage"
"$work/rack-voltage"
