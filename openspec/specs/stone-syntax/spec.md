# stone-syntax Specification

## Purpose

Parse Stone v1.0 scripts into one lossless tree and report syntax errors in a form a coding agent can apply.

## Requirements

### Requirement: Lossless parsing
The parser SHALL keep every byte of the input, comments and whitespace included, in the syntax tree.

#### Scenario: Tokens rebuild the input
- **WHEN** any input is parsed
- **THEN** the token texts in order are the input, byte for byte

#### Scenario: The examples parse
- **WHEN** the Dash, Guard or Quest script of Part C is parsed
- **THEN** there are no diagnostics

### Requirement: Bounded behavior on any input
Parsing, formatting and card extraction SHALL finish without crash, hang or undefined behavior for any byte sequence, and SHALL report a failed allocation as an error.

#### Scenario: Deep nesting
- **WHEN** the input nests deeper than the limit
- **THEN** a diagnostic `S0007` is reported

#### Scenario: Allocation failure
- **WHEN** any single allocation fails
- **THEN** the call returns an out-of-memory error and leaks nothing

### Requirement: Agent diagnostics
`stonec check --format=agent` SHALL write compact JSON with, per error, `code`, `message`, `span`, `declared_at`, `fix` (`replace_with`, `confidence`) or `null` with a `hint`, and at most one primary error per block.

#### Scenario: Rust habits
- **WHEN** a script uses `const`, `;`, `as` or `&mut`
- **THEN** the error carries a fix, and a `certain` fix applied to the source removes that error

#### Scenario: One error per block
- **WHEN** one block holds two faulty lines
- **THEN** one error is reported for that block
