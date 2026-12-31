# Tasks

## 1. Red tests

- [x] 1.1 `tests/rules/` accept and reject pairs per error code, `tests/review-cases/`, the Part C header as a file
- [x] 1.2 Test suite `checker`: examples accepted, each bad script gives its code once, certain fixes apply cleanly

## 2. Headers and names

- [x] 2.1 Header mode in the parser, header model, header rules
- [x] 2.2 Declarations, modules, scopes, recursion

## 3. Types

- [x] 3.1 Type table, literals, expressions, statements, patterns, exhaustiveness, built-ins
- [x] 3.2 Mutability, `mut` arguments, writing, entity access, systems, annotations

## 4. Flow rules

- [x] 4.1 Waits, certain waits, holds, checkpoints
- [x] 4.2 Arm conflicts, effects
- [x] 4.3 Liveness, storable data across waits, frame size

## 5. Tools

- [x] 5.1 `stonec check --host`, `--schema`, `docs/errors.md`, `README.md`

## 6. Acceptance

- [x] 6.1 Timing of 500 lines; fuzzer extended to the checker, 1 million inputs
- [x] 6.2 Windows MSVC ASan and Linux Clang ASan+UBSan; independent review of the implementation
