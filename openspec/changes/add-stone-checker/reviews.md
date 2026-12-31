# Reviews of the plan (2026-12-31)

Reviewers: a Claude Opus agent and Gemini Neon (`gemini-4-neon-high` via `agy`). All findings were taken over.

| Finding | By | Now in |
|---|---|---|
| Diagnostics could not carry a fix elsewhere or a second file | Opus | D3, locations requirement |
| Only `pub fn` shared, against rule 5 | both | D2 |
| Liveness wrong in both directions | both | D8 |
| Header rules rejected the Part C header (effects, `str`) | both | header spec, D2 |
| `use` rules rejected Quest; opaque names in header effects | both | D2 |
| Checkpoint rules incomplete | both | D9, requirement |
| Certain waits need facts per exit | both | D5 |
| `mut` across a wait | Gemini | D9 |
| Ignored `push`; `let _ =` fix invalid in an arm | both | requirement, D3 |
| One cause reported many times | Opus | D3 |
| Recursive value types | Gemini | D3 table |
| `system` rules must follow calls | Gemini | D10 |
| Frame formula incomplete | Gemini | D11 |
| Typing and effect questions the spec leaves open | both | D4, D6, D7, open questions |
