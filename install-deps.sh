#!/usr/bin/env bash
# Compatibility frontend; installed package-manager logic lives in packaging/.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
exec bash "$root/packaging/install-deps.sh" "$@"
