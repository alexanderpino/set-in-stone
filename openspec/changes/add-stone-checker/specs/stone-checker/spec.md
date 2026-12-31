# Spec Delta

## Purpose

Decides whether scripts obey the Stone language rules against their host headers, and tells an agent or a person what to change.

## ADDED Requirements

### Requirement: Names and types
The checker SHALL resolve every name and give every expression one type, rejecting unknown names, type mismatches, implicit conversions, missing match cases and recursion.

#### Scenario: Implicit conversion
- **WHEN** an `i32` is used where an `f32` is needed
- **THEN** it is rejected with a certain fix `f32(x)`

#### Scenario: Recursion
- **WHEN** a function calls itself through another
- **THEN** it is rejected

### Requirement: Mutability and writing
The checker SHALL enforce rules 3 to 7: only `mut` bindings change, `mut` arguments are written at both ends and do not overlap, parameters are read-only, and scripts write only `self.X` and their own `state`.

#### Scenario: Write to another entity
- **WHEN** a behavior assigns through `target.Health`
- **THEN** it is rejected

### Requirement: Data across ticks
The checker SHALL enforce rules 8 and 9 on `state` fields and on every value still used after a wait.

#### Scenario: Text across a wait
- **WHEN** a `str` from a host function is used after a `wait`
- **THEN** it is rejected

#### Scenario: Component held across a wait
- **WHEN** `wait ramp(mut self.Velocity)` passes component storage to a behavior
- **THEN** it is rejected

#### Scenario: List element held across a wait
- **WHEN** `wait refill(mut st.slots[2])` passes part of a `state` to a behavior
- **THEN** it is rejected

### Requirement: Waiting
The checker SHALL enforce rules 10, 11, 13, 15 and 17: where `wait` may stand, event patterns, what `hold` may override, a certain wait on every path round a loop, and checkpoints at the top level of a started script.

#### Scenario: Loop that may not wait
- **WHEN** a `loop` in a behavior has a path without a certain wait
- **THEN** it is rejected

### Requirement: Arm conflicts
The checker SHALL reject two arms of a `race` or `sync` that write the same field or local, also through calls, and a `return` or `break` that leaves a `sync` arm.

#### Scenario: Conflict through a call
- **WHEN** two arms call behaviors that write `self.Velocity`
- **THEN** it is rejected and `declared_at` points at the other write

### Requirement: Systems, results and contracts
The checker SHALL enforce rules 16, 18, 20 and 22: no ignored `Result`, the restrictions of a `system`, what `invariant` may use, and valid annotations.

#### Scenario: System reads what it writes
- **WHEN** a system reads `e.Velocity` while it writes `Velocity`
- **THEN** it is rejected

#### Scenario: Ignored result
- **WHEN** a call that returns `Result` is used as a statement
- **THEN** it is rejected with a fix `let _ =`

### Requirement: Effects
The checker SHALL infer each script's `reads`, `writes` and `emits` and reject a written effect list that is incomplete.

#### Scenario: Missing emit
- **WHEN** a behavior with `emits(damage)` also calls `alert_allies`
- **THEN** it is rejected and the fix adds `alert_allies`

### Requirement: Frame size
The checker SHALL refuse a behavior or flow whose frame exceeds 1,024 bytes and report the size per arm.

#### Scenario: Large local across a wait
- **WHEN** a `List<Vec3, 100>` is used after a `wait`
- **THEN** it is rejected with the sizes

### Requirement: Diagnostics for agents
Every rule SHALL have a stable code, and one cause SHALL give one primary error, with `declared_at` where another place matters and a `certain` fix only when applying it removes the error.

#### Scenario: One cause
- **WHEN** an unknown name is used in a long expression
- **THEN** exactly one error is reported

#### Scenario: Certain fixes compile
- **WHEN** every `certain` fix of the rejected test scripts is applied
- **THEN** none of those scripts reports that error again

### Requirement: The examples pass
The three example scripts SHALL be accepted against the header of Part C.

#### Scenario: Part C
- **WHEN** Dash, Guard and Quest are checked
- **THEN** there are no errors

### Requirement: Speed and robustness
Checking a 500-line script SHALL take under 50 ms at p99 in a release build, and any input SHALL end without crash, hang or undefined behavior.

#### Scenario: Fuzzed input
- **WHEN** a million generated and damaged scripts are checked
- **THEN** none crashes or hangs

### Requirement: Checkpoints and must-use
The checker SHALL refuse a local or `hold` that spans a `checkpoint`, a call of a routine that has one, duplicate checkpoint names, and an ignored `push`.

#### Scenario: Local across a checkpoint
- **WHEN** a local declared before `checkpoint a` is used after it
- **THEN** it is rejected

#### Scenario: Ignored push
- **WHEN** `st.items.push(1)` is a statement
- **THEN** it is rejected

### Requirement: Locations and fixes
A diagnostic SHALL name the file of its span and of `declared_at`, and a fix SHALL say which range it replaces.

#### Scenario: Fix elsewhere
- **WHEN** a call needs a section that `use` does not name
- **THEN** the error points at the call and the fix at the `use` line
