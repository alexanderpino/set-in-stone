# Tasks

## 1. Runtime library and test host

- [ ] 1.1 `stone_runtime`: C ABI host tables of design D2, value layouts, fuel table, math, `random`, strict floating-point flags
- [ ] 1.2 Test host: simulated clock, scripted events and task results, assets, call log
- [ ] 1.3 Failing tests for every scenario of `stone-interpreter` and per rule of design D10; expected logs of Dash, Guard and Quest

## 2. Execution core

- [ ] 2.1 Lower the checked module into execution nodes: slots, temporaries, places for `mut`, source lines
- [ ] 2.2 Explicit frames and pools; expressions, statements, calls, `match`, `if let`, built-ins
- [ ] 2.3 Fuel and byte limits; traps and buffered output; `requires`, `ensures`, `invariant`

## 3. Ticks and waiting

- [ ] 3.1 The five steps, start and stop checks, start numbers, chunks, budget and postponement
- [ ] 3.2 All `wait` forms, events, tasks, commands
- [ ] 3.3 `race`, `sync`, `hold`, cancellation; systems

## 4. Execution acceptance

- [ ] 4.1 Examples match their logs; repeated runs are identical
- [ ] 4.2 Timing scene of 5,000 guards; record median and p99

## 5. Debugging

- [ ] 5.1 Failing tests for every scenario of `stone-debugging`
- [ ] 5.2 Breakpoints, pause, resume, abort, stepping over arms, stop on trap
- [ ] 5.3 Call stacks, watches, list of waiting scripts
- [ ] 5.4 Time the scene again with the debugger present and no breakpoints set

## 6. Reload

- [ ] 6.1 Canonical walk, fingerprints, exact resume, checkpoints, state migration, invariants, refusal
- [ ] 6.2 Live parameters within `@range`

## 7. Finish

- [ ] 7.1 Fuzz host inputs and reload texts; Windows MSVC ASan and Linux Clang ASan+UBSan
- [ ] 7.2 Update `ROADMAP.md`, `ARCHITECTURE.md` (sections 1, 2, 3, 5) and `README.md`
