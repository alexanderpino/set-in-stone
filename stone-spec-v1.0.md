# Stone v1.0 - language spec

Status: frozen as the basis for the build; from here it changes only through an OpenSpec change. Nothing is built or measured yet.
Part A is all a script author or coding agent needs. Part B is for the VM and the host. Part C holds the examples.

**Guarantee.** Scripts know no threads, mutexes or atomics. Every script the compiler accepts runs without data races on any number
of host workers, with bit-identical results, provided the host keeps the contract in B7.

# Part A - for script authors

**Keywords.** `use let struct enum state fn behavior flow system pub mut if else match for in while loop break continue return wait race sync hold checkpoint reads writes emits requires ensures invariant true false self`. After `wait` only: `until on some every tick forever`. In effects only: `any host`.

**Types.** `bool i32 u32 i64 u64 f32 f64 str Vec2 Vec3 Quat Color EntityId Time Duration Angle Option<T> Result<T, E> List<T> List<T, N> str<N>`. Literals: `250ms 1.5s 10min 90deg [a, b] 0..n`. Conversion is explicit and traps when out of range: `f32(x) u32(x) i32(x) seconds(d)`.

**Not in the language.** null, exceptions, `?`, classes, inheritance, traits, macros, custom generics, closures, lifetimes, unsafe, threads, I/O, wall clock, mutable globals, recursion, matrices, `as`, `;`, `const`, ternary, string interpolation, `defer`, `finally`, `while let`, named or default arguments.

1. **Lines.** A newline ends a statement, except inside `(` or `[`, after a trailing operator, and in a signature before `{`. Commas separate arms, fields and variants only on one line. Struct literals in a condition need parentheses.
2. **Values.** A block's last expression is its value, also for `if`, `match` and functions. Patterns: literal, name, `_`, variant; they nest. `if let` works on `Option` and `Result`.
3. **Immutable by default.** `let mut` may change, also with `+= -= *= /=`. Assignment copies. Write `mut` at the parameter and the call; such arguments may not overlap others.
4. **Parameters.** A top-level `let` is read-only here and tunable live in the editor, within `@range(a, b)`.
5. **Visibility.** `fn` and top-level `let` are local to the file, `pub fn` is shared, all else is public.
6. **behavior and flow.** A `behavior` runs on one entity: `self` is its EntityId and `self.X` is direct. A `flow` has no `self` and writes no components. On other entities `e.X` is an `Option`. A behavior may call a flow, not the reverse.
7. **Writing.** Scripts write only `self.X` and their own `state`; the rest goes through host commands and tasks. Others see your writes next tick.
8. **state** is never copied: a parameter is a live view, writable with `mut`. State and components hold only fixed-size data: `List<T, N>` and `str<N>`, not `List<T>` or `str`. Asset handles are fine. Lists start empty, `Option` starts `None`; other fields without a default come from the host.
9. **Across a wait** only data allowed in `state` survives, and only a whole `state` may be passed as `mut`. `str` lasts one tick; storing it in `str<N>` copies it, and too long traps. Commands and tasks take no `List<T>`.
10. **Waiting.** `wait 2s`, `wait tick`, `wait forever`, `wait until <bool>`, `wait some <Option>` (gives the value), `wait on Event(filter)`, `wait <behavior, flow or task call>`. `until` and `some` take `every 200ms`. All last at least 1 tick, except behavior and flow calls. A `wait` is a statement, right-hand side, arm, subject of `if` or `match`, or sole argument of a variant.
11. **Events.** `wait on E(a, _)` gives a non-empty `List<E>`: all matches of that tick. Earlier events are missed: use `on` for a moment, `until` for a condition.
12. **race and sync.** Labelled arms run top to bottom, once per tick. `race` gives the value of the first finished arm; arms below it do not run and the rest are cancelled. `sync` waits for all and has no value. Two arms may not write the same field or local, also through calls. An arm sees this tick's writes of arms above it, last tick's of arms below. `return` and `break` may leave a `race` arm, not a `sync` arm.
13. **hold.** `hold self.X.y = v` overrides a field until the scope ends, also on cancellation. The latest hold wins.
14. **One writer per field.** A second behavior writing the same field of an entity without `hold` is refused at start. Shared values, such as gold, change through a command or task.
15. **Loops.** In behaviors and flows, every path around a `loop` or `while` must contain a certain wait.
16. **Errors.** `Result` is `Ok(v)` or `Err(e)`; ignoring one is an error, `let _ = x` discards it. Bad index, integer overflow or division by zero, no fuel and a broken invariant trap: this tick is undone and the script stops.
17. **checkpoint name.** Top level of the started script only. After a script change a save resumes at the last one passed. Locals do not survive it; parameters do.
18. **system.** `system regen(mut h: Health, r: Regen) { h.hp = min(h.hp + r.rate * dt(), h.max) }` runs over all matching entities, without `wait`, `loop` or `while`. It writes only its `mut` parameters and reads `e.X` only if it does not write X. `dt()` exists only here; elsewhere use `seconds(now() - t)`.
19. **Effects.** `reads(self.X, any.X, host.R) writes(self.X) emits(command, task)` are inferred when absent and must be complete when present. `writes` includes reading; `emits` lists what changes anything but `self`.
20. **Contracts.** `invariant` uses only state fields and their assets, and holds after every tick. Functions take `requires` and `ensures`.
21. **Built in.** `now() min max alive(e) random(lo, hi) near(pos, radius, X) all(X)`. Lists: `len push remove_at clear`, `xs[i] = v`; `push` gives `false` when full and must be checked. Math: `dot cross length distance normalize lerp slerp rotate(q, v) q1 * q2`; read parts with `v.xy`, `v.xz`.
22. **Annotations.** `@card("title", note: "...")`, `@label("key")`.

# Part B - for the VM and the host

**B1. Tick.** Steps are separated by barriers.
1. Close the event queue. Deliver events and task results.
2. Run behaviors and flows, in parallel. Component storage is frozen. Each script sees the committed world plus its own writes, also through an EntityId equal to `self`.
3. Commit writes per field. Then, in order: clean up cancelled tasks, run commands, start new tasks and take their first writes. Then starts, stops, spawns and despawns. Finally apply and release holds.
4. Run systems; two may overlap only if neither writes what the other reads or writes. Writes to a held field are dropped; a trap undoes that system's writes for that entity.
5. Between ticks only: save, load, code reload, asset reload, parameter changes. All are recorded as replay input.

A command to a destroyed entity is skipped, with a diagnostic in dev builds. A command on a held field changes the underlying value.

**B2. Order.** Each started script gets a unique, increasing start number, handed out serially and saved. Called scripts use the number of their root. Writes, commands, task requests and holds are ordered by (tick, start number, program order), never by worker. Entity lists are ordered by EntityId, `near` by distance and then EntityId.

**B3. Budget.** Runnable scripts, postponed ones first and then by start number, are divided into chunks of fixed size, independent of the worker count. Each chunk has a fixed instruction budget; what does not fit moves to the next tick and keeps its events. Fuel and temporary bytes are counted per script per tick. Instruction counts are equal in every execution mode.

**B4. Memory.** The compiled module is immutable and shared. Each worker has its own execution context, frame arena and output buffers. A script's frame does not belong to a worker, so it may continue on another one. The compiler computes the maximum frame over all arms, excluding `state`, and refuses more than 1 KB.

**B5. Parameters.** Top-level `let` values live in an immutable, versioned table. The VM picks one version before step 2 and gives every worker the same pointer. Changes build a new table in step 5; the old one is freed after the tick that used it. `--verify` proves for the whole `@range`.

**B6. Save and reload.**
- A save holds: state, frames, remaining waits, task ids and progress, holds with underlying values, start numbers, undelivered events, postponed scripts, parameters, simulation time, world seed.
- A script is unchanged if the fingerprint of its syntax tree, everything it calls and every type and host signature it uses is equal. Comments, annotations and parameter values do not count. Unchanged: exact resume. Changed: holds and tasks end, and it resumes at the last passed checkpoint that still exists, else from the start.
- Types are compared by structure and enum values saved by name. A new or changed field needs a default, or the reload is refused.
- After any load or reload the invariants are checked. On failure the fields in that invariant that have a default are reset, with a warning, and all invariants are checked again. If that fails, a reload is refused and a loaded script does not start.
- A task continues from its saved progress. Only a task marked `restarts` begins again; a load during it is not bit-identical.

**B7. Host contract** (the compiler cannot check this).
1. One script runs on one worker at a time. A state instance belongs to exactly one started script.
2. A `fn` depends only on its arguments and the committed world, has no lazy caches and is safe on every worker at once.
3. Commands and tasks are deterministic. A task that depends on a player, network, disk or async job is marked `external`; its completion tick and result are recorded.
4. Tasks change components only through the caller's buffer.
5. Two entities never share a memory word in one component, so no packed booleans across batches.
6. Every job starts with the same floating-point mode: IEEE-754, round to nearest, denormals on, no fused or reordered operations. Math functions come from Stone. `dt()` is fixed or recorded.
7. Every header item states its effects, or `pure`. Effects may name a parameter: `writes(target.Health)`. Commands with different targets may then run in parallel.
8. Components used as `self.X` exist at start; removing one stops the script.
9. Only a header `fn` or `task` may take `options: enum E` and return `E`. The caller passes the name of an enum whose variants carry no data. Scripts cannot declare such a parameter.
10. Expected failure is a `Result`, not a trap and not a bare `bool`. `Result` is always `must_use`; other results only when marked.

**Contract test.** A debug mode runs each tick with 1 and with N workers and shuffled chunks, then compares a hash of the world.

**B8. Cards.** `behavior`, `flow`, `race`, `sync`, `match`, `if`, loops, `wait`, `hold`, `checkpoint`, `return` and `break` have a card. Statements without a wait form one STEP card, including small `for` and `if` blocks. A wait inside `if` or `match` is a field of that card. A `Result` in `match` or `if let` gives an `Ok` and an `Err` lane; there is no `?`, because it would hide an exit from the card. Top-level `let` values form a parameter table, and a wait card shows the resolved time. Comments belong to the next statement and are kept. The round trip is byte-identical after one format. A `match` on an enum field of `state` inside a loop is a state diagram; a target that cannot be determined is shown as "any". A `system` is text only: one closed card shows its name, parameters and effects, and its body is edited as text.

**B9. Values and math.** Math is axis-neutral.
- `return`, `break`, `continue` and a `loop` without `break` fit every type. Arms need one common type only when the value is used.
- A literal too long for its `str<N>` is a compile error, other text traps. Commands and tasks copy `str` arguments. Assets may hold `str` and `List<T>`, because they never change.
- When a `hold` ends, the underlying value returns, including writes made to it meanwhile.
- `Result<T, E>` and `Option<T>` are allowed in `state` and across a wait when their contents are. A `Result` field needs a default or a value from the host.
- `if let` takes one pattern, an optional `else`, and no `&&`. Compound assignment evaluates its target once. Swizzles only read, name two or three different parts of a `Vec2` or `Vec3`, and give a `Vec2` or `Vec3`.
- Vectors have `+`, `-`, and `*` or `/` by `f32`; there is no element-wise product.
- `cross(a, b)` is `(a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x)`.
- `q1 * q2` is the Hamilton product: `rotate(q1 * q2, v)` turns by `q2` first, then by `q1`.
- `normalize` of a zero vector gives zero, of a zero quaternion the identity. `lerp` does not clamp. `slerp` takes the shortest path.
- Anything that depends on axes is a host header item: `look_at`, `from_euler`, `to_euler`, and `let` constants such as `UP`, `FORWARD` and `RIGHT`. Matrices and heavy linear algebra stay in the host behind a `pure` `fn` that takes and returns Stone types.

# Part C - header and examples

```text
host core
component Transform { pos: Vec3, rot: Quat } readonly
component Velocity { linear: Vec3 }
component Health { hp: f32, max: f32 }
let UP: Vec3 = Vec3 { x: 0.0, y: 1.0, z: 0.0 }
fn look_at(from: Vec3, to: Vec3) -> Quat pure
command damage(target: EntityId, amount: f32) writes(target.Health)
host d2
component Facing { dir: Vec2 } readonly
component Velocity2 { linear: Vec2 }
component Hurtbox { enabled: bool }
enum Action { Jump, Dash }
event Pressed(who: EntityId, action: Action)
host ai
asset Route { points: List<Vec3> } requires points.len() > 0
component Perception { target: Option<EntityId>, last_seen: Vec3 } readonly
component Anim { clip: str<32> }
enum MoveResult { Arrived, Blocked }
task move_to(goal: Vec3, speed: f32) -> MoveResult reads(self.Transform) writes(self.Velocity) restarts
task play_anim(clip: str) writes(self.Anim)
command alert_allies(target: EntityId, radius: f32) reads(any.Transform) writes(any.Perception)
host quest
enum Zone { MillRuins, BanditCamp }
enum PayError { TooPoor(u32), Refused }
fn in_zone(who: EntityId, zone: Zone) -> bool reads(any.Transform)
fn cleared(zone: Zone) -> bool reads(host.Quest)
task talk(who: EntityId, line: str) external writes(host.Dialogue)
task ask(who: EntityId, line: str, options: enum E) -> E external writes(host.Dialogue)
task pay(who: EntityId, amount: u32) -> Result<u32, PayError> writes(who.Wallet)
command finish_quest(success: bool) writes(host.Quest)
```

## Dash

```rust
use d2

@range(4.0, 40.0) let DASH_SPEED: f32 = 18.0
@range(50ms, 500ms) let DASH_TIME: Duration = 160ms
@range(0ms, 500ms) let IFRAMES: Duration = 120ms
@range(0ms, 3s) let COOLDOWN: Duration = 600ms
@range(0ms, 300ms) let BUFFER: Duration = 120ms

state Dash {
    pressed_at: Time = Time::ZERO
    used_at: Time = Time::ZERO
}

behavior player_dash(mut st: Dash)
    reads(self.Facing) writes(self.Velocity2, self.Hurtbox)
{
    sync {
        input => loop {
            wait on Pressed(self, Action::Dash)
            st.pressed_at = now()
        }
        dash => loop {
            wait until st.pressed_at > st.used_at && now() - st.pressed_at <= BUFFER
            st.used_at = now()
            let dir = self.Facing.dir
            sync {
                iframes => {
                    hold self.Hurtbox.enabled = false
                    wait IFRAMES
                }
                motion => {
                    hold self.Velocity2.linear = dir * DASH_SPEED
                    wait DASH_TIME
                }
            }
            wait COOLDOWN
        }
    }
}
```

## Guard

```rust
use core, ai

@range(1.0, 8.0) let PATROL_SPEED: f32 = 2.0
@range(2.0, 12.0) let CHASE_SPEED: f32 = 5.5
@range(0.5, 5.0) let ATTACK_RANGE: f32 = 1.8
@range(10.0, 100.0) let LEASH: f32 = 40.0

enum Mode { Patrol, Chase(EntityId), Search(Vec3), Return }

state Guard {
    home: Vec3
    route: Route
    next: u32 = 0
    mode: Mode = Mode::Patrol
    invariant next < route.points.len()
}

behavior fight(target: EntityId) -> Mode {
    loop {
        let goal = match target.Transform {
            Some(t) => t.pos
            None => return Mode::Patrol
        }
        if self.Perception.target != Some(target) {
            return Mode::Search(self.Perception.last_seen)
        }
        if distance(self.Transform.pos, goal) > ATTACK_RANGE {
            race {
                arrive => wait move_to(goal, CHASE_SPEED)
                repath => wait 250ms
            }
        } else {
            wait play_anim("attack")
            damage(target, 12.0)
        }
    }
}

behavior guard(mut st: Guard)
    reads(self.Transform, self.Perception, any.Transform)
    writes(self.Velocity, self.Anim)
    emits(damage, alert_allies)
{
    loop {
        match st.mode {
            Mode::Patrol => {
                st.mode = race {
                    spotted => Mode::Chase(wait some self.Perception.target every 100ms)
                    walk => loop {
                        wait move_to(st.route.points[st.next], PATROL_SPEED)
                        st.next = (st.next + 1) % st.route.points.len()
                        wait 1.5s
                    }
                }
            }
            Mode::Chase(target) => {
                sync {
                    bark => wait play_anim("alert")
                    squad => alert_allies(target, 15.0)
                }
                st.mode = race {
                    combat => wait fight(target)
                    leash => {
                        wait until distance(self.Transform.pos, st.home) > LEASH every 200ms
                        Mode::Return
                    }
                }
            }
            Mode::Search(last) => {
                st.mode = race {
                    found => Mode::Chase(wait some self.Perception.target every 100ms)
                    look => {
                        wait move_to(last, PATROL_SPEED)
                        wait play_anim("look_around")
                        Mode::Patrol
                    }
                }
            }
            Mode::Return => {
                wait move_to(st.home, CHASE_SPEED)
                st.mode = Mode::Patrol
            }
        }
    }
}
```

## Quest

```rust
use quest

@range(1min, 30min) let TRAIL_TIME: Duration = 10min

enum Ending { Rescued, Betrayed, TooLate }

enum Plan {
    @label("plan.pay") Pay
    @label("plan.fight") Fight
}

state SmithQuest {
    player: EntityId
    smith: EntityId
    trust: u32 = 0
    invariant trust <= 3
}

@card("Betaal losgeld")
flow ransom(mut q: SmithQuest) -> Ending {
    match wait pay(q.player, 200) {
        Ok(_) => {
            q.trust = min(q.trust + 1, 3)
            Ending::Rescued
        }
        Err(PayError::TooPoor(_)) => {
            wait talk(q.player, "camp.too_poor")
            Ending::Betrayed
        }
        Err(PayError::Refused) => {
            wait talk(q.player, "camp.refused")
            Ending::Betrayed
        }
    }
}

@card("Overval het kamp")
flow assault(q: SmithQuest) -> Ending {
    race {
        smith_dies => {
            wait until !alive(q.smith) every 500ms
            Ending::TooLate
        }
        victory => {
            wait until cleared(Zone::BanditCamp) every 500ms
            Ending::Rescued
        }
    }
}

@card("De verdwenen smid")
flow missing_smith(mut q: SmithQuest) -> Ending
    reads(any.Transform, host.Quest)
    emits(ask, finish_quest, pay, talk)
{
    @card("Praat met Mara")
    wait talk(q.player, "mara.intro")

    checkpoint search

    @card("Volg het spoor", note: "Daarna is de smid verplaatst")
    let in_time = race {
        tracks => {
            wait until in_zone(q.player, Zone::MillRuins) every 500ms
            true
        }
        too_slow => {
            wait TRAIL_TIME
            false
        }
    }
    if !in_time {
        finish_quest(false)
        return Ending::TooLate
    }

    checkpoint camp

    @card("Bereid je voor")
    sync {
        brief => wait talk(q.player, "camp.brief")
        travel => wait until in_zone(q.player, Zone::BanditCamp) every 500ms
    }

    @card("Hoe bevrijd je de smid?")
    let ending = match wait ask(q.player, "camp.plan", Plan) {
        Plan::Pay => wait ransom(mut q)
        Plan::Fight => wait assault(q)
    }

    @card("Afronding")
    finish_quest(ending == Ending::Rescued)
    ending
}
```
