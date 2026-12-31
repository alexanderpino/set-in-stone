# stone-cards Specification

## Purpose

Give an editor the card view of a script (B8 of the language spec) and apply its edits to the syntax tree.

## Requirements

### Requirement: Card data
`stonec cards` SHALL write JSON with the parameter table and one card list per behavior and flow, following B8.

#### Scenario: A system is closed
- **WHEN** a script holds a `system`
- **THEN** it is one closed card with its name, parameters and declared effects

#### Scenario: State diagram
- **WHEN** a loop holds a `match` on an enum field of `state`
- **THEN** the card carries the variants and transitions, with `any` for a target that cannot be determined

#### Scenario: Result lanes
- **WHEN** a `match` or `if let` takes a `Result`
- **THEN** its lanes are marked `ok` and `err`

### Requirement: Edits are tree edits
Card edits SHALL change the syntax tree and be written out by the formatter; an edit that would change the structure around it SHALL be refused.

#### Scenario: Inverse restores the bytes
- **WHEN** an edit and then the inverse it returned are applied to a formatted script
- **THEN** the result equals that script, byte for byte

#### Scenario: Text that means something else in place
- **WHEN** an edit puts a struct literal without parentheses into an `if` condition
- **THEN** the edit is refused
