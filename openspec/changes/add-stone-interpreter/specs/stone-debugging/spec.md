# Spec Delta

## Purpose

Lets an engine or editor stop, step through, inspect and change running Stone scripts while the game is being developed.

## ADDED Requirements

### Requirement: Breakpoints
A host SHALL be able to set and clear a breakpoint on a file and line, in behaviors, flows, functions and systems, optionally for one script instance or, in a system, one entity.

#### Scenario: Line without a statement
- **WHEN** a breakpoint is set on a blank or comment line
- **THEN** it moves to the next statement and the line used is returned, or it is reported unbound when there is none

#### Scenario: One instance
- **WHEN** a breakpoint is limited to one of 100 guards
- **THEN** only that guard stops there

#### Scenario: Breakpoint on a wait
- **WHEN** a breakpoint is on a `wait` that polls every 200 ms
- **THEN** it stops once, when the arm reaches the wait

#### Scenario: Kept over a reload
- **WHEN** lines are inserted above a breakpoint and the file is reloaded
- **THEN** the breakpoint is bound again and its line is reported

### Requirement: Pausing suspends the simulation
At a breakpoint the run call of the current step SHALL return a paused status, and no script, clock or commit SHALL advance until the host resumes.

#### Scenario: Editor on the same thread
- **WHEN** a breakpoint is hit on the thread that drives the editor
- **THEN** the call returns and the editor stays usable

#### Scenario: Refused call
- **WHEN** the host sets a parameter or commits while paused
- **THEN** the call returns an error and nothing changes

#### Scenario: Abort the tick
- **WHEN** the host aborts a paused tick
- **THEN** nothing of that tick is committed

### Requirement: Stepping
A host SHALL be able to step into, over and out, following one script and one arm, and to cancel a step.

#### Scenario: Step over a wait
- **WHEN** a paused arm steps over a `wait 5s` and the host keeps running ticks
- **THEN** it pauses when that arm reaches its next statement

#### Scenario: Step into arms
- **WHEN** a step into a `race` is made
- **THEN** it pauses at the first statement of the first arm

#### Scenario: Arm cancelled
- **WHEN** the stepped arm loses its `race`
- **THEN** it pauses at the statement after the `race` in the enclosing arm

#### Scenario: Script ends
- **WHEN** the stepped script ends, traps or is restarted
- **THEN** the step ends and the host is told why

### Requirement: Inspection
While paused or between ticks, a host SHALL be able to read the call stack of each arm, and locals, parameters, `state` fields, `self.X` and field or index paths into them, as that script sees them. Reading SHALL NOT change anything.

#### Scenario: Value of this tick
- **WHEN** a script is paused after writing `self.X`
- **THEN** the watch shows the new value

### Requirement: Waiting scripts are visible
A host SHALL be able to list running scripts with, for each live arm, the line it waits on and what it waits for.

#### Scenario: Guard on patrol
- **WHEN** a guard is patrolling
- **THEN** the list shows the `spotted` arm waiting on the target and the `walk` arm waiting on `move_to`

### Requirement: Stop on a trap
When enabled, a trap SHALL pause before anything is discarded, and resuming SHALL then carry out the trap and finish the step.

#### Scenario: Division by zero
- **WHEN** stop on trap is on and a script divides by zero
- **THEN** it pauses at that line with its locals readable

#### Scenario: Broken invariant
- **WHEN** stop on trap is on and an invariant fails at the end of a run
- **THEN** it pauses at the invariant with `state` readable

### Requirement: Reload applies between ticks
A reload SHALL take effect only in step 5, and a reload requested while paused SHALL apply after the current tick.

#### Scenario: Edit at a breakpoint
- **WHEN** a script is changed while paused
- **THEN** the old code finishes the tick and the new code runs from the next

### Requirement: Reload of an unchanged script
A script that is unchanged by the definition of rule B6 SHALL resume exactly where it was.

#### Scenario: Only comments and parameter values changed
- **WHEN** a file is reloaded with new comments and a new parameter value
- **THEN** every waiting script continues at its wait and uses the new value

#### Scenario: Annotation added
- **WHEN** `@card` is added above a statement before the one a script waits on
- **THEN** the script continues at the same wait

### Requirement: Reload of a changed script
A changed script SHALL keep its `state` and arguments, end its holds and tasks, and continue at the last passed `checkpoint` that still exists, else from the start.

#### Scenario: After a checkpoint
- **WHEN** a quest that passed `checkpoint camp` is changed below it
- **THEN** it continues at `checkpoint camp`

### Requirement: Invariants after a reload
After a reload, the defaulted fields named by a failing invariant SHALL be reset with a warning and all invariants checked again.

#### Scenario: Shorter route
- **WHEN** a reload leaves `next` outside the route
- **THEN** `next` is reset, `mode` is kept and a warning is returned

### Requirement: Refused reload
A reload SHALL be refused, keeping the old version running, when the checker rejects it, a new or changed `state` field has no default, a running script's parameters change or it disappears, or an invariant stays broken.

#### Scenario: Syntax error while editing
- **WHEN** a half-typed file is reloaded
- **THEN** the diagnostics are returned and the scripts run on unchanged

### Requirement: Live parameters
A host SHALL be able to set a parameter between ticks within its `@range`, every script using it from the next tick, and a reload SHALL keep that value unless the file's value changed.

#### Scenario: Out of range
- **WHEN** a value outside `@range` is set
- **THEN** it is refused and the old value stays

#### Scenario: Reload after tuning
- **WHEN** a tuned parameter's file value is unchanged and the file is reloaded
- **THEN** the tuned value stays
