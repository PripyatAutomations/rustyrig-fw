#!/usr/bin/env bash
# Smoke-test the user-visible RustyScript example against the installed VM.
set -euo pipefail
cd "$(dirname "$0")/../.."
if ! pkg-config --exists librustyscript; then
   echo "SKIP: librustyscript development package not installed"
   exit 0
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} -std=gnu2x -Wall -Wextra ${RR_WARNING_FLAGS:-} -O2 \
    rrclient/tests/script_examples.c -o "$work/script_examples" \
    $(pkg-config --cflags --libs librustyscript)
"$work/script_examples" rrscripts/ascii-art.rrs

"$work/script_examples" rrscripts/cfgwizard.rrs --parse-only
for name in voltmeter wire-sag annotation-editor callsign-az channel-memories hotkey-manager rack-keyboard hf-conditions soundboard; do
   "$work/script_examples" "rrscripts/$name.rrs" --parse-only
done

# Wizard pages are executable RustyScript modules, not restricted layout descriptors.
for page in rrscripts/ui/cfgwizard/*.rrs; do
   "$work/script_examples" "$page" --parse-only
done

${CC:-cc} -std=gnu2x -Wall -Wextra ${RR_WARNING_FLAGS:-} -O2 \
    rrclient/tests/cfgwizard_pages.c -o "$work/cfgwizard_pages" \
    $(pkg-config --cflags --libs librustyscript)
for page in rrscripts/ui/cfgwizard/*.rrs; do
   "$work/cfgwizard_pages" "$page"
done
