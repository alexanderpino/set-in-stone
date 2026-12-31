# Stone - architecture

Embeddable library for C++ and C# hosts. Implements `stone-spec-v1.0.md` (Stone v1.0); rule numbers and B-sections refer to it.

## 1. Modules and ABI

| Module | Contents | Depends on |
|---|---|---|
| `stone_compiler` | Lexer, lossless syntax tree, formatter, checker, `--verify`, bytecode writer | nothing |
| `stone_vm` | Bytecode loader, interpreter, scheduler data, save and reload | nothing |
| `stone_abi` | Flat `extern "C"` surface over both | the two above |
| `stone.hpp` | Header-only C++20 wrapper: RAII handles, `stone::Expected<T, Error>` | `stone_abi` |
| `Stone.Net` | NuGet package: `LibraryImport`, native binaries per platform | `stone_abi` |
| `stonec` CLI | `check`, `fmt`, `cards`, `verify` | `stone_compiler` |

- C++20, CMake, no third-party runtime dependency. Test-only dependencies stay out of the shipped targets.
- A shipped game may link `stone_vm` without the compiler and load bytecode. **Bytecode is trusted input.** Mods are loaded as source and compiled on the machine, so the checker always runs.
- ABI rules: opaque handles, fixed-width integers, pointer plus length for text and arrays, result codes. Every struct and vtable starts with its size and version, so fields can be added at the end.
- **No exceptions, no RTTI.** Every C++ target, tests included, builds with `-fno-exceptions -fno-rtti` (Clang) or `/EHs-c- /GR-` (MSVC). Failed allocation is a result code. `stone.hpp` also compiles in hosts that do use exceptions; host callbacks must catch their own.
- `stone::Expected<T, E>` is a small type of our own, not `std::expected`: that needs C++23, which would raise the floor for every host.
- **Layout over the ABI**, little-endian:

| Type | Layout |
|---|---|
| `Vec2`, `Vec3` | `{x, y}` 8 bytes, `{x, y, z}` 12 bytes; 4-byte aligned |
| `Quat` | `{x, y, z, w}` 16 bytes, 4-byte aligned |
| `Angle` | `f32` in radians |
| `Time`, `Duration` | `i64` in nanoseconds of simulation time |
| `EntityId`, `bool` | `u64`, one byte |
| `Option`, `Result`, `enum` | `u32` tag in declaration order, then the payload at its own alignment |
| `List<T, N>`, `str<N>` | `u32` length, then room for N elements or N bytes of UTF-8 |

- Field offsets and column stride come from the host at registration, so a host may pad `Vec3` to 16 bytes for SIMD. Padding after a `Vec3` also moves the next field, so stride alone is not enough.
- C#: all interop structs are `unmanaged`; the assembly sets `DisableRuntimeMarshalling`. Booleans cross as one byte. Callbacks are `UnmanagedCallersOnly` function pointers, resolved once at load. The hot path throws nothing and returns `readonly struct StoneResult<T>`; a host callback that throws is caught at the boundary and traps the script. Stone allocates nothing on the managed heap during a tick. **Limit:** a garbage collection caused by the C# game itself can still pause workers.

## 2. Host contract by capability

| Part | Required | Contents |
|---|---|---|
| Core | yes | Allocator (size, alignment, tag), simulation clock, log sink |
| `ECS` | for components | Resolve a component, enumerate column spans for a query, locate one entity, structural changes |
| `Events` | for `wait on` | Hand over the closed event queue of the tick |
| `Tasks` | for host tasks | Start, cancel, save progress, resume; completions are collected in step 1 |

- A missing capability is a load error that names the header item that needs it, never a crash at run time.
- **Component access never costs a call per field.** The ECS returns spans of (pointer, stride, count). The VM resolves an entity once per script per tick; storage is frozen in step 2, so the address stays valid.
- A column is a list of spans, never one array. EnTT stores components in pages, 1,024 elements by default; Arch stores them in managed arrays per chunk.
- `adapters/entt.hpp` hands out one span per page. `adapters/arch.cs` pins the chunk arrays a tick uses, never longer: once from the start of step 2 until the structural changes in step 3, and again from there to the end of step 4. No pin survives between ticks, so the garbage collector can keep compacting. Columns that the host allocates itself belong on the Pinned Object Heap. Adapters are reference code outside the core and are versioned separately.
- The host header is the single source for bindings. At load the VM takes field offsets and stride from the host's registration, and refuses a missing field or a field of another type or size.

## 3. VM, concurrency and memory

**Stone creates no threads.** The host calls the phases from its own job system:

| Step (B1) | Call | Threads |
|---|---|---|
| 1 Deliver | begin tick; returns the number of chunks | one |
| 2 Scripts | run chunk *i* on worker *w* | any number |
| 3 Commit | commit tick | one; commands with different targets may be split |
| 4 Systems | run system batch *j* on worker *w* | any number |
| 5 Maintain | save, load, reload, set parameter | one |

The end of each step is a barrier owned by the host. In dev builds a call in the wrong step returns an error.

| Data | Owner | Lifetime |
|---|---|---|
| Bytecode and schema | shared, immutable | until reload, swapped in step 5 |
| Parameter table | shared, immutable, versioned | freed after the last tick that used it |
| Execution context, frame arena | one per worker | arena reset per script |
| Output buffer (writes, commands, task requests) | written by one worker, one segment per chunk | consumed in step 3 |
| Script frame | fixed-size block from a pool | life of the script |
| `state` | separate block, owned by one started script | life of the instance |

- **Scripts are stackless.** A frame is a wait point plus its live locals, laid out by the compiler, at most 1 KB. No operating-system fibers and no separate stacks, so a frame can be saved and can move to another worker.
- **Merging needs no global sort.** Postponed scripts and new ones are each already in start-number order, so step 3 merges two sorted runs (B2).
- Read-only lookup data such as column addresses is resolved at load, never patched into bytecode while running.
- Fuel is checked at loop heads and calls, plus the declared cost of host functions. Temporary bytes are charged at allocation.
- The build disables fused and reordered floating point. Identical results are promised for one build on one CPU architecture, not across architectures.

## 4. Compiler, tooling and verification

| Layer | When | Contents | Budget |
|---|---|---|---|
| Check | always | Types, effects, arm conflicts, certain waits, storable data, frame size | < 50 ms p99 for 500 lines, < 100 ms with formatting |
| `--verify` | on request, CI | `invariant`, `requires`, `ensures` | time limit per obligation, then `unknown` |
| Contract test | dev and CI | 1 against N workers, shuffled chunks, hash of the world | no limit |

- `stonec check --format=agent` runs without a host or a VM; it needs only scripts and headers. Output is JSON, one primary error per block, with `code`, `span`, `declared_at` and `fix` (`replace_with`, `confidence`) or `null` plus `hint`.
- `--verify` covers integers with addition, multiplication by a constant, `min`, `max` and `% n`, plus booleans, enums and list lengths. Everything else is `unknown` and is checked at run time.
- **One lossless syntax tree** serves the checker, formatter and cards. Comments are part of it. Card edits are tree edits sent as JSON; the formatter alone writes text. Formatting twice gives the same bytes.
- The checker keeps no state on disk, so an editor may run it per keystroke.

## 5. Not in v1

- JIT or ahead-of-time compilation. Platforms that forbid generated code are therefore supported from the start.
- A debugger protocol (DAP) and a language server. JSON diagnostics and a trace of wait points take their place.
- A visual editor. Stone delivers the card data and applies edits to it.
- Loading untrusted bytecode, bit-identical results across CPU architectures, network replication, a package manager.
- Threads, an ECS or a job system of its own.
- Matrices, heavy linear algebra and anything that assumes an axis convention; these stay in the host.
