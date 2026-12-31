# Reviews of the plan (2026-12-31)

Reviewers: a Claude Opus agent and Gemini Neon (`gemini-4-neon-high` via `agy`). Both found the first version too vague or in conflict with the language spec. All findings were taken over.

| Finding | By | Now in |
|---|---|---|
| A trap undid only writes; invariants checked after commit; systems treated as scripts | both | D6, traps and contracts requirements |
| Host contract lacked commands, assets, options, task buffers, start values | both | D2, host contract |
| Script limits and chunk budget confused; byte limit dropped | both | D5, limits requirement |
| Start and stop rules (rules 14, B7.1, B7.8) missing | both | start and stop requirement, holds requirement |
| Annotations shifted saved positions; parameter values changed the fingerprint | both | D9 |
| Breakpoints lost on reload; hit rule undefined | Opus, Gemini | D8, breakpoints requirement |
| A step could stay armed forever | both | stepping requirement |
| No rules for the host while paused | both | D7 |
| Math, `random` and shared library missing | both | D1, D6 |
| Coverage of language rules too thin | Opus | D10 |
| Reload: parameters, invariant reset, live values | both | reload requirements |
| Interpreter comes before the VM go-or-stop gate | both | proposal, owner decision |
| Checker output not specified | Gemini | D0 |
| Temporaries and `mut` places for suspending | Gemini | D3 |
| Timing scene before ticks existed | Gemini | task 4.2 |
