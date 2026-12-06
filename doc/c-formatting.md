# C formatting

RustyRig now uses **clang-format 15+** with the canonical `.clang-format`
from `rustyrig-fw`. We no longer run GNU indent or Uncrustify as part of
the formatting pass. GNU indent has corrupted valid C99 compound literals.

The style uses three-space indentation, spaces rather than tabs, same-line
opening braces, `} else {`, and a 160-column limit. Short `if`, `for`,
`while`, `do`, function and block bodies are not collapsed onto one line.
`InsertBraces: true` adds missing control-flow braces, but this rewrite
deserves extra review: clang-format does not perform a full semantic analysis.

Install tooling on Debian with `sudo apt install clang-format`.

From the rrpk root:

```sh
./toolkit.sh indent --self-test
./toolkit.sh indent --check
./toolkit.sh indent --file src/librustyaxe/librustyui/core/workspace.c
./toolkit.sh indent
```

`--self-test` checks one-line blocks and compiles a C11 fixture containing
compound literals. `--check` shows files that would change, without writing
anything, and returns nonzero if formatting is pending. The `--file` flag
limits the formatting pass to one tracked source file.

From a standalone `rustyrig-fw` checkout:

```sh
bash tools/indent.sh --self-test
bash tools/indent.sh --check
bash tools/indent.sh
```

Do not format third-party `ext/`, generated files, `www/` or build output.
Keep tree-wide formatting in a dedicated change and compile/test afterward.
`clang-format` is safer for compound literals than GNU indent, but neither
formatting nor the fixture smoke test guarantees semantic equivalence across
all C sources.

If a previous formatter pass produced uncommitted broken changes, first
inspect `git diff`. To restore a specific file **only when it has no other
uncommitted work you want to retain**, use:

```sh
git restore --source=HEAD -- path/to/file.c
```

Avoid `git reset --hard` and avoid discarding unrelated edits.
