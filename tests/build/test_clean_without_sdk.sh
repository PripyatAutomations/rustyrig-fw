#!/bin/sh
# Regression: cleanup must not need installed librustyscript, hamlib, etc.
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
cat > "$tmp/pkg-config" <<'EOF'
#!/bin/sh
# Simulate a machine with no external SDK packages installed.
exit 1
EOF
chmod +x "$tmp/pkg-config"
# -n verifies parsing and prerequisites without deleting generated files.
for profile in rrclient rrserver; do
    if ! PATH="$tmp:$PATH" make -n PROFILE="$profile" distclean >"$tmp/output" 2>&1; then
        cat "$tmp/output" >&2
        echo "FAIL: distclean requires development SDK for $profile" >&2
        exit 1
    fi
done
echo "PASS: clean/distclean parse without development SDKs"
