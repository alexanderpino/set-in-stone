# Spec Delta

## Purpose

Runs checked Stone scripts directly in a host process, tick by tick, so an engine can see whether they work without building anything.

## ADDED Requirements

### Requirement: Only checked scripts run
The interpreter SHALL load a set of scripts and host headers only when the checker accepts it, and SHALL otherwise report the checker's diagnostics and leave what was already loaded running.

#### Scenario: Script with an error
- **WHEN** a script with a type error is loaded
- **THEN** nothing of it starts and the diagnostics of `stonec check` are returned

### Requirement: Tick semantics
The interpreter SHALL run behaviors, flows, functions and systems in the five steps of rule B1, ordering writes, commands, task requests and holds by tick, start number and program order.

#### Scenario: Own writes are visible
- **WHEN** a behavior writes `self.X` and reads it in the same tick
- **THEN** it reads the new value and other scripts read the old one until the next tick

#### Scenario: Command order
- **WHEN** two scripts issue a command in one tick
- **THEN** the host receives them in start-number order

#### Scenario: Command to a destroyed entity
- **WHEN** a command targets an entity that no longer exists
- **THEN** it is skipped with a diagnostic

### Requirement: Starting and stopping scripts
The host SHALL start a script with its arguments, `state` and the fields without a default, and the interpreter SHALL refuse a start that breaks an invariant, rule 14 or B7.1, or lacks a component it uses.

#### Scenario: Second writer
- **WHEN** a second behavior that writes the same field of an entity without `hold` is started
- **THEN** the start is refused and names the field

#### Scenario: State in use
- **WHEN** a script is started on a `state` that another script holds
- **THEN** the start is refused

#### Scenario: Component removed
- **WHEN** a component used as `self.X` is removed
- **THEN** the script stops and its holds and tasks end

### Requirement: Waiting and arms
The interpreter SHALL carry out every form of `wait`, `race` and `sync`, and event delivery, as rules 10 to 12 describe.

#### Scenario: The three examples
- **WHEN** Dash, Guard and Quest run against a test host with a recorded sequence of events and task results
- **THEN** the host receives the expected calls in the expected ticks

#### Scenario: Losing arm
- **WHEN** one arm of a `race` finishes
- **THEN** arms below it do not run in that tick, and the others are cancelled with their holds and tasks

#### Scenario: Arm order
- **WHEN** one arm writes a local that another arm reads in the same tick
- **THEN** an arm below sees the new value and an arm above sees it next tick

#### Scenario: Missed event
- **WHEN** an event arrives while no arm waits for it
- **THEN** a later `wait on` does not receive it

### Requirement: Holds
`hold` SHALL override a field until its scope ends, the latest hold winning, while writes by commands change the underlying value and writes by systems are dropped.

#### Scenario: Hold ends
- **WHEN** a held field was written by a command and the hold ends
- **THEN** the field shows the value the command wrote

### Requirement: Traps
A trap in a script SHALL discard everything that script did in that tick, stop it, end its holds and tasks, and report code, script and line.

#### Scenario: Trap after a command
- **WHEN** a script issues a command, writes `state` and then indexes past the end of a list
- **THEN** the host receives no command, `state` is unchanged and the report names the line

#### Scenario: Trap in a system
- **WHEN** a system traps on one entity
- **THEN** only its writes for that entity are undone and it continues with the next

### Requirement: Contracts are checked while running
The interpreter SHALL check `requires` and `ensures` on each call and every `invariant` when a script's run of a tick ends, before commit, and a failure SHALL trap.

#### Scenario: Broken invariant
- **WHEN** a script leaves `trust` above its invariant
- **THEN** nothing of that tick is committed and the report names the invariant

### Requirement: Limits and budget
Fuel and temporary bytes per script per tick SHALL trap when exceeded, and a chunk whose budget is used up SHALL postpone its remaining scripts to the next tick with their events.

#### Scenario: Endless loop
- **WHEN** a function loops forever
- **THEN** the script traps for lack of fuel and the tick ends

#### Scenario: Budget exhausted
- **WHEN** a chunk's budget runs out
- **THEN** the scripts not yet started run in the next tick and keep their events

### Requirement: Fuel is independent of the backend
Fuel SHALL be charged by a published cost table per source construct and tested at loop heads and calls, so that every backend traps and postpones at the same places.

#### Scenario: Fuel per script
- **WHEN** a recorded run is repeated
- **THEN** the fuel used by each script in each tick is the same

### Requirement: Host contract
The host SHALL connect through versioned C ABI tables for clock, components, events, tasks, commands, assets and header functions, and a missing item SHALL be a load error that names it.

#### Scenario: Missing command
- **WHEN** a script calls a command the host has not registered
- **THEN** loading fails and names that command

#### Scenario: Asset contract
- **WHEN** a route without points is bound where `requires points.len() > 0`
- **THEN** it is refused

### Requirement: Testable without a game
The host SHALL control the clock and the world seed and supply events and task results, and the same recorded inputs, including reloads and parameter changes, SHALL give the same host calls and state.

#### Scenario: Long wait
- **WHEN** a test advances simulated time by ten minutes
- **THEN** a `wait 10min` completes without ten real minutes passing

#### Scenario: Repeat run
- **WHEN** a recorded run that uses `random` is repeated
- **THEN** every host call and every `state` value is the same
