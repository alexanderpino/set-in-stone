# Reviews of design and red tests (2026-12-31)

Reviewers: a Claude Opus agent and Gemini Neon (`gemini-4-neon-high` via `agy`). Both saw the design and tests, not the implementation.

| Finding | By | Done |
|---|---|---|
| Arm ids, `arms`, `-1`, `else if` fields undefined | both | D6, tests |
| Insert index rules contradicted each other | Opus | tests, D6 |
| Generator wrote `match wait tick()` | both | generator |
| `same_shape` untested, comment placement unchecked | Opus | tests |
| `set` round trips could pass by refusing | Opus | tests require success |
| Several edits in one request unspecified | Opus | D6, tests |
| Fuzzer skipped cards and edits on broken input | both | fuzzer |
| `certain` fixes that would not parse | Opus | parser, tests |
| Dangling comments and blank lines in insert/delete | both | D6, tests |
| Postfix chains escaped the nesting limit | both | parser, tests |
| State diagram test too weak, `any` untested | both | tests |
| Comment between `}` and `else` | Opus | tests |
| Struct literal rule worded too narrowly | Gemini | D3, tests |
| `@card` on a STEP statement lost; `if let` with `wait` refused | Gemini | cards, parser, tests |
| `pub let` accepted against rule 5 | Gemini | `S0012` |
| Lossless checks looked at tokens, not the tree | Gemini | tests walk the tree |
| Failed allocations in later stages untested | Gemini | tests (found one swallowed failure in cards) |
| Vacuous `fmt` assertion in the CLI test | Gemini | test |
| Note without title; `Vec::append` overflow | Gemini | edits, `base.hpp` |
