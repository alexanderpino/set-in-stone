# Design

## Context

`add-stone-syntax` delivers the lossless tree (`include/stone/syntax.hpp`). `add-stone-checker` comes first. `ARCHITECTURE.md` sections 2 and 3 describe the host contract and the five-step tick for the VM, which does not exist yet.

## Goals / Non-Goals

**Goals, in this order:** see whether a script works and why not; behave as the VM will; no build step; host code written once; reasonable speed.

**Non-Goals:** speed thresholds, parallel workers, save and load, DAP, continuing changed code at the same line.

## Decisions

**D0 What the checker hands over.** A checked module: the tree, the header model (components, enums, events, assets, commands, tasks, functions, constants), the symbol behind every name, the type of every expression, effects per script, and the checkpoints and parameters of each script.

**D1 Modules.** `stone_runtime`: host tables, value layouts, fuel table, math, `random`; no compiler dependency, shared with the VM. `stone_interp`: links `stone_runtime` and the compiler. Development builds link `stone_interp`; games link `stone_vm`.

**D2 One host contract**, C ABI structs that start with size and version:

| Part | Carries |
|---|---|
| Core | allocator, clock, log, world seed |
| ECS | components, queries for `system`, `near` and `all`, entity lookup, removal and destruction |
| Events | the closed event queue of a tick |
| Tasks | start, cancel, progress, completion, and the caller's write buffer (B1.3, B7.4) |
| Commands | one entry per header command |
| Assets | handles, read-only `List<T>` and `str` views; asset `requires` is checked when an asset is bound |
| Functions and constants | header `fn` and `let`; `options: enum E` passes variant names and labels (B7.9) |

A script is started by the host with its arguments, its `state` object and the `state` fields that have no default.

**D3 Prepared tree, explicit stacks.** At load each checked script is lowered into a compact array of execution nodes: names resolved to slots, offsets and host function pointers fixed, literals converted, each node with its source line. Every intermediate value gets its own slot, so a script can stop inside an expression. A `mut` argument is a typed place (frame slot, `state` field or component field), not a copy. Execution is a loop over explicit frames, one stack per arm; arms form a tree with unique ids. Alternatives: recursion over the syntax tree (cannot suspend); a thread or fiber per script (Stone creates no threads).

**D4 Speed comes second.** The obvious costs are avoided from the start, because they are cheap to avoid then: no string lookups while running and pooled frames. Optimisations that remove statements, locals or source positions are not made. A scene of 5,000 guards is timed so that a slowdown is noticed.

**D5 Fuel.** A table gives the cost of each construct of the checked tree; header items charge their declared cost. Two different limits: fuel and temporary bytes **per script per tick**, which trap (rule 16) and are tested at loop heads and calls; and a budget **per chunk**, which only decides between scripts: a script starts while the chunk has budget left, then runs to its end; otherwise it and the rest are postponed. Because limits are tested only at those points, a backend may add charges per straight run of code. Chunk size, budget and limits are shared settings.

**D6 Same results.** Math, `random` and strict floating-point flags (B7.6) live in `stone_runtime`. `random` is a function of world seed, start number, tick and call index. Writes, commands, task requests, holds and `state` changes of a script are buffered until its step 2 run ends; `invariant` is checked then, before commit. A trap throws the buffer away. Systems buffer per entity.

**D7 Debugging sits inside the five steps.** The run call of step 2 or step 4 returns `Paused`. `resume` finishes that step, or pauses again; the host then runs the other steps as usual. A step command only arms a target (script, arm, depth), which stays armed across ticks. While paused the host keeps component storage unchanged; the interpreter looks addresses up again after `resume`. Allowed while paused: inspect, change breakpoints, resume, step, abort the tick, request a reload. Other calls return an error.

**D8 Breakpoints live outside the code.** They are stored as file, line and optional instance or entity, and bound to nodes after each load. Stoppable places are statements and arm bodies. A `wait` stops once, when it is reached, not at every poll.

**D9 Reload.** One canonical walk, skipping trivia, annotations and separating commas, gives both the fingerprint (B6, with parameter names and types but not values) and the position numbers in a saved frame, so equal fingerprints map exactly. A new version is loaded, checked and migrated on a copy; only then is it swapped in, in step 5. Releasing holds and cancelling tasks happens in that call, and the host allows component access during it.

**D10 Tests.** A test host with a simulated clock, scripted events and task results and a recorded log of host calls. Recorded inputs include seed, reloads and parameter changes (B1.5). The same logs later judge the VM. There is at least one test per rule 6 to 18 and 21 and per applicable point of B1 to B3 and B9.

## Risks / Trade-offs

- [Two backends can drift apart] → shared runtime library, one fuel table, recorded logs.
- [Large change] → execution (tasks 1 to 4) and debugging (5 and 6) can be two pull requests.
- [The VM gate fails] → the interpreter stays as the development backend; the owner decides on the game backend.

## Open Questions

- Assumed: restarting at a checkpoint is enough. Continuing a changed script at the same line with its locals would change rule B6.
