#!/usr/bin/env bash
# Format tracked first-party C with clang-format (no GNU indent/Uncrustify).
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
formatter=${CLANG_FORMAT:-clang-format}
if ! command -v "$formatter" >/dev/null 2>&1; then
   printf 'clang-format is required (install clang-format >= 15).\n' >&2
   exit 1
fi
version=$("$formatter" --version)
if [[ ! $version =~ version[[:space:]]+([0-9]+) ]] || ((10#${BASH_REMATCH[1]} < 15)); then
   printf 'Requires clang-format >= 15 (found: %s).\n' "$version" >&2
   exit 1
fi
style="file:$root/.clang-format"
workdir=$(mktemp -d)
trap 'rm -rf "$workdir"' EXIT

# Test formatting and C syntax, especially compound literals lost by GNU indent.
cat > "$workdir/smoke.c" <<'C'
typedef struct { int x, y; } format_rect_t;
typedef struct { unsigned rgb[3]; } format_theme_t;
int format_smoke(int x, format_rect_t *out, format_theme_t *theme) {
   if (x) { x++; } else { x--; }
   if (x) x++;
   for (int i = 0; i < 2; i++) out[i] = (format_rect_t){0};
   if (theme) *theme = (format_theme_t){{1, 2, 3}};
   while (x < 9) x++;
   do { x--; } while (x > 2);
   return x;
}
C
"$formatter" --style="$style" "$workdir/smoke.c" > "$workdir/formatted.c"
if grep -Eq 'if[[:space:]]*\(x\)[[:space:]]*\{[^}]*\}' "$workdir/formatted.c" ||
   grep -Eq 'if[[:space:]]*\(x\)[[:space:]]*x\+\+;' "$workdir/formatted.c"; then
   printf 'clang-format left one-line if bodies; aborting.\n' >&2
   cat "$workdir/formatted.c" >&2
   exit 1
fi
if command -v cc >/dev/null 2>&1; then
   if ! cc -std=c11 -fsyntax-only "$workdir/formatted.c"; then
      printf 'clang-format damaged compound-literal syntax; aborting.\n' >&2
      exit 1
   fi
else
   printf 'C compiler required for formatter safety preflight.\n' >&2
   exit 1
fi

mode=${1:---write}
case "$mode" in
   --self-test)
      [[ $# == 1 ]] || exit 2
      printf 'clang-format syntax and one-line control smoke test passed.\n'
      exit 0 ;;
   --check|--write)
      [[ $# -le 1 ]] || exit 2 ;;
   *)
      printf 'Usage: %s [--self-test|--check|--write]\n' "$0" >&2
      exit 2 ;;
esac

changed=0
total=0
# Standalone mode formats the current tracked checkout only; rrpk toolkit
# discovers and formats every repo from its own script.
while IFS= read -r -d '' file; do
   case "$file" in
      ext/*|*/ext/*|vendor/*|*/vendor/*|build/*|*/build/*|debian/*|*/debian/*|www/*|*/www/*|snippets/*|*/snippets/*) continue ;;
      librrprotocol/wire-registry.h|inc/eeprom_layout.h|inc/eeprom_types.h) continue ;;
   esac
   [[ -f "$file" && ! -L "$file" ]] || continue
   total=$((total+1))
   "$formatter" --style="$style" "$file" > "$workdir/formatted.c"
   if ! cmp -s "$file" "$workdir/formatted.c"; then
      changed=$((changed+1))
      if [[ "$mode" == --check ]]; then
         printf 'Would format: %s\n' "$file"
      else
         cat "$workdir/formatted.c" > "$file"
      fi
   fi
done < <(git ls-files -z -- '*.c' '*.h')
printf 'Processed %d C files (%d %s).\n' "$total" "$changed" "$([[ "$mode" == --check ]] && echo pending || echo changed)"
if [[ "$mode" == --check && $changed -gt 0 ]]; then exit 1; fi
