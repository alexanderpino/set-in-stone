# Proposal

## Why

`stonec check` only finds syntax errors. Rules 3 to 22 of the spec, which carry the guarantee that accepted scripts cannot race, are not enforced, and nothing downstream (the interpreter, the VM) can run a script without names, types and effects. This is roadmap step 2.

## What Changes

- Parse host header files (`host`, `component`, `enum`, `event`, `asset`, `let`, `fn`, `command`, `task`).
- Check scripts against them: names, types, mutability, state storability, waits, arm conflicts, effects, contracts, frame size.
- `stonec check --host <header> <scripts>`: agent diagnostics with stable codes, `declared_at` and fixes; `--schema` prints scripts with their inferred effects and frame sizes.
- A library result, the checked module, that the interpreter and the VM read.
- Tests: an accepted and a rejected script per rule, the five review cases, the three examples.

Out of scope: `--verify` (proving `invariant`, `requires`, `ensures`), running anything, bytecode, a language server.

## Capabilities

### New Capabilities
- `stone-host-headers`: declaring what a host offers, in header files.
- `stone-checker`: accepting or rejecting scripts by the rules of the spec.

### Modified Capabilities

## Impact

- `stone_compiler` grows a header mode in the parser and the checker itself; `stonec check` takes `--host`.
- `add-stone-interpreter` depends on the checked module.
- No new dependencies.
