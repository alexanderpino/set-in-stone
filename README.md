# Stone

Parser, checker, formatter and cards for `stone-spec-v1.0.md`. There is no interpreter or VM yet.

## Build and test

Needs CMake 3.25+, a C++20 compiler and, for tests, Python (through `uv`; without `uv` the token budget test is not registered).

```sh
# Windows, MSVC with AddressSanitizer
cmake --preset windows-msvc-asan
cmake --build --preset windows-msvc-asan
ctest --preset windows-msvc-asan -E fuzz      # seconds
ctest --preset windows-msvc-asan -R fuzz      # 1 million inputs, several minutes

# Linux, Clang with AddressSanitizer and UndefinedBehaviorSanitizer
cmake --preset linux-clang-asan-ubsan
cmake --build --preset linux-clang-asan-ubsan
ctest --preset linux-clang-asan-ubsan
```

`windows-msvc-release` and `linux-clang-release` work the same way. If the installed libstdc++ is newer than your `clang++` understands, pick a newer compiler: add `-DCMAKE_CXX_COMPILER=clang++-23` to the configure step.

A failing fuzz input is printed with its number; `stone_fuzz --only N` runs it again.

## Use

```sh
stonec check --host game.stonehost a.stone b.stone    # types and rules; exit 1 when there are errors
stonec check --format=agent --host game.stonehost a.stone
stonec check --schema --host game.stonehost a.stone   # inferred effects and frame sizes
stonec fmt [--write | --check] file.stone
stonec cards file.stone                    # card data as JSON
stonec cards file.stone --edit edits.json [--write]
```

A header declares what the host offers (spec Part C); a script sees a section only when `use` names it, and the checker
searches for no files itself. All scripts given together share their declarations, except plain `fn` and top-level `let`.
Error codes are in `docs/errors.md`. The JSON shapes are in
`openspec/changes/archive/2026-12-31-add-stone-syntax/design.md`, D6; `check` adds `file` to an error or `declared_at`
in another file than the first script, and `span` to a fix that replaces another range than the error's.

## Layout

| Path | Contents |
|---|---|
| `include/stone/` | public headers |
| `src/` | `lexer`, `parser` (tree), `format`, `diagnostics`, `cards` and `slots` (card model), `edits` |
| `src/check/` | checker: `declare`, `types`, `body` (typing and local rules), `flow` (waits, effects, arms, frames) |
| `tools/stonec/` | command line |
| `tests/` | own harness, suites, generator, fuzzer, CLI and token checks |
