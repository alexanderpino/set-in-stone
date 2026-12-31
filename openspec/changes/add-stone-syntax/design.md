# Design

## Context

Greenfield. Binding inputs: `stone-spec-v1.0.md` (rule numbers and B-sections below), `ARCHITECTURE.md` (C++20, no dependency, no exceptions or RTTI, failed allocation is a result code), `ROADMAP.md` section 1.

## Goals / Non-Goals

**Goals:** one tree for parser, formatter and cards; bounded behavior on any input.
**Non-Goals:** header syntax, any semantic check, the C ABI, incremental reparsing.

## Decisions

### D1. Flat arena tree
A `Tree` is four growable buffers, nothing allocated per node:

| Buffer | Element | Size |
|---|---|---|
| `text` | source bytes, then the bytes of edit fragments | 1 B |
| `tokens` | `{offset u32, length u32, kind u8}`, trivia included | 12 B |
| `nodes` | `{kind u8, first_child u32, child_count u32}` | 12 B |
| `children` | `u32`: token index, or node index with the top bit set | 4 B |

A node's children are one contiguous range. Spans are derived from the first and last token. Line and column are computed only when a diagnostic is written. Comments are tokens; a comment before a statement is a sibling in the statement list, so "belongs to the next statement" (B8) is a rule over siblings, not a pointer. An edit appends a new child range and repoints one node; the old range stays unused until the tree is dropped. Input is limited to 16 MiB, so `u32` is enough.
*Rejected:* a pointer tree (one allocation per node); immutable green/red trees (two layers, for incremental reuse we do not need).

### D2. Containers over an allocator hook
`Vec<T>` holds trivially copyable `T`, grows through `Allocator` and returns `false` on failure. No `std::vector` or `std::string` in shipped code: without exceptions they abort on failure. `Expected<T, Error>` is our own.

### D3. Recursive descent with newline context (rule 1)
The parser looks at the next significant token and whether a newline came before it. A newline ends a statement unless the parser is inside `(` or `[` (a counter, reset inside `{`), or has just consumed a trailing operator (it then reads the operand whatever line it is on). Signature parts are read regardless of newlines.
- Binary operators are one flat node per precedence level (`a + b - c` is one node), so long chains do not deepen the tree. Levels, low to high: `..`, `||`, `&&`, comparisons (not chainable), `+ -`, `* /  %`, unary `! -`, postfix.
- Other nesting, postfix links (`.b`, `()`, `[0]`) included, is limited to 128 (`S0007`), which bounds recursion everywhere.
- `Name {` is a struct literal, except in an expression that a block follows (`if`/`while` condition, `if let` value, `match` subject, `for` iterable, `requires`/`ensures`, and a `wait` inside those) unless parenthesized.
- `pub` belongs to `fn` only (rule 5); elsewhere it is `S0012`.
- `Result<T, E>`: generic arguments are types or integers; `Ok`/`Err` are ordinary patterns.
- `if let PATTERN = expr block [else ...]`, no `&&` (B9).
- `+= -= *= /=` make an assignment node whose target must be a path, field or index; nothing is desugared, so the target is evaluated once later.
- Swizzles are field access in the tree; which names are swizzles depends on the type and is the checker's job.
- `until some on every tick forever` are identifiers that are keywords only after `wait`. `wait` is accepted only where rule 10 lists it; whether a call taking it is a variant is left to the checker.
- A trailing comma at a line end is accepted and dropped by the formatter.
- Assumption: only `//` comments (the spec shows no other form); `/* */` is an error.
- Assumption: `else` on a new line is accepted and joined, unless a comment keeps them apart.

### D4. One primary error per block
Each brace block and each top-level item reports its first error, then skips to the next line of that block. Rust habits are consumed as if written correctly, so the tree stays useful. An error at end of file is reported once. Codes `S00xx` syntax, `S01xx` Rust habits. Columns are 1-based byte columns.
A fix is `certain` only where the replacement parses in that place: `&mut` outside an argument or parameter has no fix, and `;` inside `()`/`[]` is not treated as a line end.

### D5. Formatter: preserve vertical choices, normalize the rest
The formatter walks the tree and decides only the whitespace between significant tokens. Statements, arms and block braces always break. Where a newline is optional (inside `()`/`[]`, after a trailing operator, before an effects clause, after an annotation) the author's choice is kept. A brace list of a declaration or struct literal is multi-line when the author broke it. At most one blank line, none after `{` or before `}`. Indent four spaces, LF. Output depends only on tokens, comments and those choices, which is why it is idempotent.
*Rejected:* a line-width pretty printer: more code, and it would rewrap the Part C examples.

### D6. Cards
Every **list** (file, block, arm list) and **element** (item, statement, arm) has a path id: `r`, `r/4`, `r/4/0`, `r/4/0/2`; element = list id + index, list = element id + k-th list under it. One function enumerates these for both output and edits.

Output (`stonec cards file.stone`):
```json
{"version":1,"file":"guard.stone",
 "params":[{"id":"r/1","name":"PATROL_SPEED","type":"f32","value":"2.0","range":["1.0","8.0"]}],
 "items":[{"id":"r/8","kind":"behavior","name":"guard","title":null,"note":null,
   "params":["mut st: Guard"],"effects":{"reads":["self.Transform"],"writes":[],"emits":[]},
   "body":{"list":"r/8/0","cards":[
     {"id":"r/8/0/0","card":"loop","fields":{},"comments":[],"lanes":[{"list":"r/8/0/0/0","label":null,"cards":[]}]}]}}]}
```
- `card`: `step wait race sync match if if_let loop while for hold checkpoint return break continue`.
- Consecutive plain statements form one `step` card with `statements:[{id,source}]`; `if`/`for` qualify while their blocks hold at most 3 statements and nothing that has a card of its own (`wait`, `return`, `break`, `continue`, `hold`, `checkpoint`, `match`, `race`, `sync`, loops). A statement with `@card` starts a new `step` and titles it.
- `if let` on a `Result` marks its blocks `ok`/`err`, like a `match`.
- `fields` are source fragments: `duration`, `condition`, `every`, `event`, `call`, `subject`, `value`, `target`, `bind`, `name`, `pattern`. A `wait` that is the subject of `if`/`match` is a field of that card. A wait on a parameter carries `resolved` with its value.
- `system`: `{"kind":"system","closed":true,...}` without body. Effects are the declared ones; inferred effects arrive with the checker.
- `match` on an enum field of `state` inside a loop: `"diagram":{"states":[...],"transitions":[{"from":"Patrol","to":"Chase"}]}`. Targets come from assignments to that field in the arm, following `race` arms, block values and local calls' `return`s; anything else is `any`.
- `insert` takes `index` 0..count, or -1 to append.
- A `race`/`sync`/`match` card names its arm list in `arms`; each lane is `{list,label,cards}`. An arm with a `{}` body adds `id` (the arm) and `fields` (`pattern` or `label`), and `list` is its block. An arm without braces has `list: null` and one card whose `id` is the arm: deleting that card deletes the arm, and nothing can be inserted into it.
- `else if` branches have the fields `condition_2`, `condition_3`, ...
- Parameter rows are edited with `set` on `value`, `type`, `min`, `max`.
- Cards and edits on a tree with syntax errors fail with `Syntax`.
- Lanes of a `Result` match carry `"result":"ok"|"err"`.

Input (`stonec cards file.stone --edit edits.json`):
```json
{"edits":[
  {"op":"set","id":"r/8/0/0","field":"duration","value":"200ms"},
  {"op":"insert","list":"r/8/0","index":1,"source":"wait 1s","blank_before":false},
  {"op":"delete","id":"r/8/0/0"}]}
```
Edits apply in order, so an id means the position at that moment; the inverse lists them backwards; if one is refused, nothing is returned.
An insert at `i` goes before the leading comments of element `i`; an append goes before the comments that precede `}`.
Reply: `{"ok":true,"source":"...","inverse":{"edits":[...]}}`. A fragment is parsed by the same parser into the same arena and grafted as a subtree. `set` with `value:null` removes an optional field (`title`, `note`, `every`); a note cannot exist without a title. `delete` also restores `next_blank_before`, the blank line in front of what follows. `delete` takes the element with its leading comments and trailing comment; its inverse also records the blank lines around it. After the edits the tree is formatted, reparsed and compared structurally; a difference or a syntax error refuses the whole request.

### D7. Tests
Own harness (about 80 lines), so no test dependency can reach a shipped target. Deterministic mutation fuzzer: input `i` depends only on seed and `i`, so `--only i` reproduces it. Allocation-failure test fails the n-th allocation for every n. Token budget with `tiktoken` through `uv`, registered only where `uv` exists.

## Risks / Trade-offs

- [Kept line breaks mean two authors can get different canonical text] → byte identity is only promised from a formatted file (B8).
- [MSVC has no UBSan] → UBSan runs in the Linux Clang preset.
- [Part A is 1492 of 1500 tokens] → the check fails the build on growth.
