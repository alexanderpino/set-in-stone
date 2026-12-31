# Proposal

## Why

Stone v1.0 is specified but nothing is built. Every later roadmap proposal (checker, VM, persistence) needs one parser and one lossless syntax tree, so that comes first.

## What Changes

- New C++20 library `stone_compiler`: lexer, recovering parser, lossless syntax tree, formatter, card JSON out and card edits in.
- New CLI `stonec` with `check` (syntax errors only, `--format=agent` JSON), `fmt` and `cards`.
- Fixes for Rust habits: `const`, `;`, `as`, `&`/`&mut`, `?`.
- CMake project, own test harness, fuzzer, token-budget check on Part A of the spec.

Out of scope: host headers (`host`, `component`, `command`, ...) — the header parser is a deliverable of `add-stone-checker`; type, effect and name checks; `verify`.

## Capabilities

### New Capabilities
- `stone-syntax`: parsing Stone scripts into a lossless tree and reporting syntax errors.
- `stone-format`: canonical source text.
- `stone-cards`: card data of a script and tree edits sent as JSON.

### Modified Capabilities

## Impact

New code under `include/`, `src/`, `tools/`, `tests/`. No runtime dependency. Test-only: Python (stdlib) and `tiktoken` through `uv`.
