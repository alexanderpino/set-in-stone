# Stone - roadmap of OpenSpec proposals

In order; each builds on the one before. Every proposal also requires: tests written first, clean AddressSanitizer and UndefinedBehaviorSanitizer runs, and builds on Windows (MSVC, `/EHs-c- /GR-`) and Linux (Clang, `-fno-exceptions -fno-rtti`) without warnings. The sanitizer check that needs RTTI (`vptr`) stays off.
All times are measured on one named reference machine, release build, and reported as median and p99.

## 1. `add-stone-syntax`
**Scope.** Parse the full v1.0 grammar into one lossless tree, and write it back as canonical text or as card data. Delivers `stonec fmt`, `stonec cards` and `stonec check` for syntax errors.
**Deliverables.** Lexer, parser with recovery, formatter, card JSON out and edits in, fixes for Rust habits (`const`, `;`, `as`, `&mut`, `?`), the three examples as test files.
**Done when**
- Formatting is idempotent and keeps every comment on the three examples and at least 200 generated scripts.
- A card edit followed by its inverse gives the original bytes.
- 1 million fuzzed inputs give no crash or hang.
- Part A of the spec stays below 1,500 tokens, counted with `cl100k_base` in CI.

## 2. `add-stone-checker`
**Scope.** Check scripts against host headers: types, effects, arm conflicts, certain waits, storable data and frame size. Produces the agent diagnostics.
**Deliverables.** Header parser, type and effect inference, `check --format=agent`, a stable list of error codes, inferred effects in the module schema.
**Done when**
- Every rule in Part A that can be broken has at least one accepted and one rejected script.
- Every case in `tests/review-cases/` is rejected with its own error code:
  - `system-reads-written-component`: a system reads `e.Velocity` while it writes `Velocity`.
  - `wait-holds-component`: `wait ramp(mut self.Velocity)` keeps a reference to component storage across ticks.
  - `wait-holds-list-element`: `wait refill(mut st.slots[2])` while another `race` arm clears the list.
  - `str-across-wait`: a `str` from a host `fn` is used after a `wait`.
  - `list-escapes-tick`: a host command declares a `List<Vec3>` parameter.
- An ignored `Result` is an error; a `match` on one that misses `Ok` or `Err` is too.
- 500 lines: < 50 ms p99, with 5 ms as the reported aim.
- One cause gives one primary error; every `certain` fix compiles when applied.
- A frame over 1 KB is refused, with the size per arm.

## 3. `add-stone-vm-core` - **go or stop**
**Scope.** Run `fn` and `system` through the C ABI in a sandbox, on one worker. Measure against Luau before anything else is built.
**Deliverables.** Bytecode, interpreter, column-wise systems, allocator and logging hooks, fuel and byte limits, `stone.hpp`, a benchmark set fixed before the first measurement.
**Done when**
- Scalar set: geometric mean at most 1.5 times the time of Luau's interpreter.
- Systems over 100,000 entities: faster than the fastest Luau variant, native code generation included.
- An endless loop stops within its tick, and the host continues; no allocation bypasses the allocator hook.
- A minimal host is under 50 lines, and the library has no third-party runtime dependency.
- **If either speed target is missed, work stops and the owner decides on the backend.** Proposals 1 and 2 stay usable.

## 4. `add-stone-parallel-tick`
**Scope.** Run behaviors and flows with the five-step tick on any number of host workers. Includes `wait`, `race`, `sync`, `hold`, events, tasks and commands.
**Deliverables.** Stackless frames, chunks with fixed budgets, output buffers and merge, `Events` and `Tasks` capabilities, contract-test mode, `adapters/entt.hpp`.
**Done when**
- The world hash is equal for 1, 2, 4, 8 and 16 workers with shuffled chunks, over 10,000 ticks with 5,000 guards, also when the budget postpones scripts.
- ThreadSanitizer (Clang, Linux) reports nothing on that run.
- No frame exceeds 1 KB; arena reset is < 0.05 ms in total at 5,000 scripts; no allocation in a tick after warm-up.
- A second script started on a `state` that is in use is refused.
- A deliberately broken host function (hidden cache) is caught by the contract test.
- Step 2 and step 3 times are reported separately for 1 to 16 workers.

## 5. `add-stone-persistence`
**Scope.** Live parameters, save and load, hot reload with checkpoints, and run-time contracts with repair.
**Deliverables.** Versioned parameter table, save format with version, fingerprints, `checkpoint`, task progress, checks on load and reload, replay log.
**Done when**
- Save, load and continue gives the same hash as running on, for a save at every tick of the three examples.
- A save during `pay` never charges twice.
- Reload of a 500-line script with 5,000 running scripts: < 100 ms, all unchanged `state` fields kept.
- A changed parameter is used by every worker from the next tick, and a replay reproduces it.
- A shortened route repairs `next` with a warning; a reload that cannot be repaired is refused and the old version keeps running.

## 6. `add-stone-dotnet-and-verify`
**Scope.** The C# host package and `--verify`. The two are independent; split them if one blocks the other.
**Deliverables.** `Stone.Net` with native binaries, `adapters/arch.cs`, a C# sample, the verifier with counterexamples.
**Done when**
- The world hash of the guard scene is the same from C# and from C++ on the same machine.
- No pinned handle exists between ticks, and spawning and destroying entities during the run stays correct with a compacting collection forced every 100 ticks.
- 0 bytes allocated on the managed heap per tick after warm-up; the C# host is under 50 lines without the adapter.
- `next < route.points.len()` and `trust <= 3` are proven; without the `requires` on `Route` the counterexample is an empty route.
- No verdict of "proven" is broken by 1 million random runs; every obligation ends within its time limit.
