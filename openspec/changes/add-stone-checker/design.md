# Design

## Context

`add-stone-syntax` gives a lossless tree per file, one primary syntax error per block and JSON diagnostics. There is no `tests/review-cases/` yet.

## Goals / Non-Goals

**Goals:** every rule of Part A that can be broken is rejected with its own code; the Part C header and the three examples pass without a change; one cause gives one primary error; 500 lines in under 50 ms; no exceptions, no RTTI, no std containers in the library.

**Non-Goals:** proofs, code generation, incremental checking.

## Decisions

**D1 Stages over the tree.** Parse headers and scripts; collect declarations from all files; check each body in one bidirectional type pass that records per node its type and the symbol of every name; then flow analyses over the typed bodies. No separate typed IR: side tables keyed by node index.

**D2 Headers** use the same parser in a header mode. A file holds `host name` sections; the CLI takes `--host` files and searches nothing. Names inside headers resolve over all loaded sections. In scripts `use` governs names used in bodies and types; effect clauses may name any loaded component and any `host.R`. `readonly` binds scripts, not commands and tasks. A component named only in a header effect (`who.Wallet`) is an opaque name. All declarations of script files are shared, except plain `fn` and top-level `let` (rule 5); duplicate shared names are refused.

**D3 Diagnostics.** Each has its file, a span, an optional `declared_at` with its own file, and an optional fix with its own range. Codes are `H0xxx` for headers and `E0xxx` for scripts, one constant table, listed in `docs/errors.md`. At most one primary error per block; errors with the same cause (a missing `use`, a broken declaration) are reported once per file. A fix is `certain` only when applying it removes the error and leaves none in what it wrote. Adding `mut` at a call is `certain` only when the marked call passes its own checks (writable, whole state, no overlap), run silently, and the call is not inside a `race` or `sync` arm.

| Codes | Rules |
|---|---|
| E01xx | names, modules, visibility (5), recursion |
| E02xx | types, patterns, exhaustiveness (2, B9), recursive types |
| E03xx | mutability and `mut` arguments (3), parameters (4) |
| E04xx | `self`, writing, entity access (6, 7) |
| E05xx | state and storable data, across a wait (8, 9) |
| E06xx | waiting, events, arms, holds, loops, checkpoints (10 to 13, 15, 17) |
| E07xx | results, systems, effects, contracts, annotations (16, 18 to 20, 22) |
| E08xx | built-ins and frame size (21, B4) |

**D4 Types.** Interned. Integer literals take any integer type from context, float literals `f32` or `f64`; unresolved ones are settled at the end of the body as `i32` and `f32`; an integer literal is never a float (certain fix `12.0`). Conversions are calls. `Some None Ok Err` are built in. `Time::ZERO` and `Duration::ZERO` exist. `==` works on same-type fixed values and `str`; `<` on numbers, `Time`, `Duration`, `Angle`. `Time ± Duration`, `Time - Time`, `Duration ± Duration`, `Angle ± Angle`; `Vec * f32`, `Vec / f32`, unary `-`. `f32 * Vec` is refused with a fix; `Duration * f32` does not exist. `a..b` is only a `for` iterable. `str` converts to `str<N>` and back by copy; `str<N>` compares with literals. List operations are methods; `len` gives `u32`, indexes are `u32`. A type name is a value only for an `enum E` parameter. Event arguments are values compared for equality, or `_`. A value that is not used needs no common type across arms. `loop` without `break` and `return` fit every type. An error type silences everything that follows from it.

**D5 Waits are certain per exit.** For every construct the analysis keeps which exits (normal, `continue`, `break`, `return`) can be reached without a certain wait. `sync` is certain if any arm is, `race` if every arm that can finish is, `if` and `match` if every branch is, `while` and `for` may run zero times, a called behavior or flow is certain only if it always is.

**D6 Effects.** A command goes in `emits`; its own `reads` and `writes` are not added to the caller. A task adds its `self.X` effects to the caller's `reads` and `writes`, and goes in `emits` when it writes anything else. Host `fn` reads are added. `hold self.X.y` writes `self.X`. `near(.., X)` and `all(X)` read `any.X`. `state` is not listed. A missing clause is inferred; a written one must cover what is inferred and may list more. A task or call with `self` effects in a `flow` is refused.

**D7 Arm conflicts** compare write paths: a path conflicts with its own prefix, two indexes of one list conflict, `hold` counts as a write. `continue` may not leave a `sync` arm.

**D8 Live across a wait** is backward liveness through the structured body, loops to a fixed point. `until` and `some` expressions are read again after their suspension; `for` keeps its list and index; arms start from the entry of the `race` or `sync`, and what a sibling arm reads after a suspension is live too. Only live locals and non-`state` parameters must be storable (rule 9). A `state` is a reference: passed on whole, counted as 8 bytes.

**D9 `mut` and checkpoints.** A `mut` parameter of a behavior or flow must be a `state`, and across a call that waits only a whole `state` may be passed as `mut`. No local lives across a `checkpoint`, no `hold` spans one, names are unique, and a routine with one may not be called.

**D10 Systems** are checked through the functions they call: no waits or loops, no commands or tasks, writes only to `mut` parameters, no read of `any.X` for a written `X`, no duplicate component parameter, no `mut` on `readonly`.

**D11 Frame size** follows `ARCHITECTURE.md` section 1 (`Color` 16 bytes, asset handle 8): a wait point costs its live bytes plus 16, plus the frame of a called behavior or flow; sequential points take the largest; arms add up. Over 1,024 is refused with the size per arm.

**D12 The checked module** (`stone/check.hpp`): trees, header model, symbol per name, type per expression, per routine its parameters, effects, checkpoints and frame size. The interpreter lowers it.

**D14 `@range`** is judged after all constants, which are worked out in dependency order, each in its own type: integers exactly, `Duration` in whole nanoseconds, `f32` and `Angle` rounded after every step. A constant already in error is not judged again. A value is literals, `ZERO`, constants (of a header too: its written value is the value), parentheses, `-` and `+ - * / %`. Anything else is E0708, never a silent pass. A written type wraps at most 16 `Option`, `Result` or `List` (E0211). An `invariant` names no top-level `let` (rule 20).

**D13 Tests.** Accepted and rejected scripts per code, the five review cases, the Part C header and examples, every certain fix applied and rechecked, a timing test, the fuzzer extended.

## Risks / Trade-offs

- [The spec leaves typing open] → D4 to D9 write the choices down.
- [Large change] → names and types can merge before the flow rules if needed.

## Deferred

| Not yet | Kept possible | Trigger |
|---|---|---|
| `if` and struct fields in a `@range` value | E0708 refuses them, so accepting later breaks no script | the interpreter: its constant evaluator replaces `number_of` |
| A constant computed from a tunable one is judged for the default only | dependency order is already known | live editing of parameters |
| Names with equal 64-bit FNV-1a hashes share a bucket under any seed | the index is behind `HashIndex` | compiling scripts from untrusted authors |
| The nesting limit is not applied to inferred types; past 32 a value counts as not storable | one constant, `kMaxTypeDepth` | a script that hits it |

## Open Questions

Choices the owner should confirm, each the stricter or the only workable reading: the result in `ensures` is named `result`; `Duration * f32` does not exist; arms may not both `hold` one field; `continue` may not leave a `sync` arm; a `flow` may not call anything with `self` effects.
