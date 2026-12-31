# stone-format Specification

## Purpose

Write a parsed Stone script back as canonical source text; the formatter is the only writer of source.

## Requirements

### Requirement: Idempotent formatting
Formatting formatted text SHALL give the same bytes.

#### Scenario: Examples are canonical
- **WHEN** an example of Part C is formatted
- **THEN** the output equals the input

#### Scenario: Generated scripts
- **WHEN** a generated script is formatted twice
- **THEN** the second output equals the first

### Requirement: Nothing is lost
Formatting SHALL keep every comment and every token other than redundant separators, and the output SHALL parse to the same structure.

#### Scenario: Comments
- **WHEN** a script with comments in any position is formatted
- **THEN** the output holds the same comments in the same order

### Requirement: Syntax errors block formatting
The formatter SHALL refuse a tree with syntax errors.

#### Scenario: Broken input
- **WHEN** `stonec fmt` gets a script with a syntax error
- **THEN** it reports the diagnostics, writes no source and exits non-zero
