# Tasks

## 1. Red

- [x] 1.1 CMake project, presets, public headers and stubs; verify the build succeeds with no warnings
- [x] 1.2 Test suite for the three specs, fuzzer, token check, CLI test; verify the tests fail for "not implemented"
- [x] 1.3 Review of design and tests by an Opus agent and a Gemini Neon agent; verify every finding is fixed or answered

## 2. Parser

- [x] 2.1 Allocator containers and JSON; verify the allocation and JSON tests pass
- [x] 2.2 Lexer and lossless tree; verify the lossless tests pass
- [x] 2.3 Parser with recovery and diagnostics; verify the syntax and diagnostics tests pass

## 3. Formatter

- [x] 3.1 Formatter; verify golden, idempotence and comment tests pass

## 4. Cards

- [x] 4.1 Card output; verify card shape tests pass
- [x] 4.2 Edits and inverses; verify round-trip tests pass

## 5. CLI and verification

- [x] 5.1 `stonec check|fmt|cards`; verify the CLI test passes
- [ ] 5.2 Windows MSVC ASan and Linux Clang ASan+UBSan runs of all tests, 1 million fuzz inputs; verify clean output
- [x] 5.3 README with build and test commands; verify the commands run as written
