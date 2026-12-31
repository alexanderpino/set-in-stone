# Proposal

## Why

While a game is being built, the question is whether a script works, and why not. That needs breakpoints, watches and reload, not the last bit of speed. The roadmap reaches execution only at `add-stone-vm-core` and keeps a debugger outside v1. The Nebula editor needs both sooner.

## What Changes

- An interpreter that runs checked scripts in process, on one worker, with no build step. It is the engine's development backend; the VM stays the backend of a running game.
- The whole tick of rules B1 to B3, including `wait`, `race`, `sync`, `hold`, events, tasks and commands.
- A runtime library shared with the VM: host contract as a versioned C ABI, value layouts, fuel table, math and `random`.
- A debug API: breakpoints, pause, stepping, call stacks, watches, waiting scripts, stop on a trap.
- Hot reload by rule B6, and live parameters by rule 4. This is not edit-and-continue: a changed script restarts at its last checkpoint.
- Priorities: first correct results and good debugging, then speed. It should be as fast as is reasonable, but where the two conflict debugging wins, and no speed threshold rejects the change.

Out of scope: bytecode, parallel workers, save and load, DAP and a VS Code extension, the C# package, debugging a shipped game, continuing a changed script at the same line with its locals, watching arbitrary expressions.

## Capabilities

### New Capabilities
- `stone-interpreter`: running checked scripts against a host, tick by tick.
- `stone-debugging`: inspecting, stepping and reloading running scripts.

### Modified Capabilities

## Impact

- Depends on `add-stone-checker`, which must hand over a checked module (design D0).
- New modules `stone_runtime` (no compiler dependency) and `stone_interp` (links the compiler). `stone_vm` stays free of the compiler.
- **Roadmap.** Owner decision of 2026-12-31: the interpreter comes before `add-stone-vm-core` and its go-or-stop speed gate, and stays useful if that gate fails. It takes the one-worker tick semantics from step 4 and reload, checkpoints and live parameters from step 5. Step 4 keeps parallel workers, 1 KB stackless frames and the world hash across worker counts; step 5 keeps save, load and replay.
- `ARCHITECTURE.md`: sections 1 (modules), 2 (commands, assets, queries, seed), 3 (fuel) and 5 (a debug API is in v1; DAP is not).
- `add-stone-vm-core` gets a reference: same inputs, same results, same fuel.
