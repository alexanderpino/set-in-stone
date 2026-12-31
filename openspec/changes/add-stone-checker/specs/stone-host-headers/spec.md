# Spec Delta

## Purpose

Lets a host declare, in text files, the components, events, assets, constants, functions, commands and tasks its scripts may use.

## ADDED Requirements

### Requirement: Header files
The system SHALL read header files made of `host name` sections with `component`, `enum`, `event`, `asset`, `let`, `fn`, `command` and `task` items, reporting syntax errors with the same diagnostics as scripts.

#### Scenario: Example header
- **WHEN** the header of Part C is checked
- **THEN** it is accepted

### Requirement: Modules
A script SHALL see the items of a section only when it names that section in `use`.

#### Scenario: Missing use
- **WHEN** a script calls `damage` without `use core`
- **THEN** the error says which section declares it and the fix adds it to `use`

### Requirement: Header rules
The system SHALL reject a `fn`, `command` or `task` that states neither effects nor `pure`, a `List<T>` in a command or task parameter, and `options: enum E` anywhere but on a `fn` or `task`.

#### Scenario: List escapes the tick
- **WHEN** a command declares a `List<Vec3>` parameter
- **THEN** the header is rejected

#### Scenario: Unstated effect
- **WHEN** a `fn` states neither effects nor `pure`
- **THEN** the header is rejected
