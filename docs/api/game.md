# sang.game — gameplay components

Package `sang.game` (folder `sang/game/`, namespace `sang.game`): small, pure,
deterministic gameplay components shared by games. No GPU, no clock, no I/O;
the only dependency is `sang.core.base` (deterministic hash mixer). Every
component is plain data: clone a game state to snapshot it, restore the clone
to resume (the pattern that later multiplayer work, issue #53, can build on;
nothing network-related is provided here).

Games fold the component fingerprints into their own `ProofHasher` and hand
the resulting `fn(S) -> u64` to `sang.proofs.replay_run`, so same seed + same
inputs give the same fingerprint chain on the same build and platform.

## Identifiers (ids.blood)

An `IdBook` issues persistent `u64` ids starting at 1; `GAME_ID_NONE` (0)
means no id. The book only moves forward: within one history `id_create`
never issues an id twice, not after `id_retire` tombstones it, and not after
a restart that keeps the book. The book travels with the game state:
restoring an older snapshot rewinds issuance to that snapshot, and replaying
from it reissues exactly the same ids, which is required because the replay
is the same history re-run. Two copies of a book are two independent
histories: each issues its own ids, and equal ids across copies are expected,
not a reuse within one history. Retired ids stay valid as historical
references: events may still name them, and `id_book_hash` folds the
retired list.

- `id_book_new()` — an empty book; the first `id_create` returns 1.
- `id_create(mut b)` — issues the next id, in place; returns
  `Result<u64, IdError>` and fails with `.Exhausted` at `u64.MAX` (that id is
  never issued).
- `IdError` — enum: `Exhausted` (the book reached `u64.MAX`).
- `id_retire(mut b, id)` — retires an id; false when never issued or already
  retired, and changes nothing then.
- `id_book_hash(b)` — state fingerprint (folds next, the retired length and
  each retired id in order, one field per mixer round, with the
  `sang.core.base` mixer).

## Events (events.blood)

A `GameEvent` is plain data: a game-defined `kind`, two entity ids (`source`,
`target`) and a game-defined `value` word. An `EventQueue` preserves emission
order (FIFO) and refuses pushes beyond its fixed capacity: `event_push`
returns false and increments the public `dropped` counter, so an overflow is
signalled by the return value, the counter and the state hash, never
silently.

- `event_queue_new(capacity)` — a queue holding at most `capacity` pending
  events (0 refuses every push).
- `event_push(mut q, e)` — appends; false and `dropped += 1` when full.
- `event_pop(mut q)` — removes and returns the oldest pending event, or
  `.None`.
- `event_queue_hash(q)` — state fingerprint (capacity, dropped, pending
  length, then each pending event's kind, source, target and value, one
  field per mixer round).

## Zone triggers (triggers.blood)

A `TriggerZone` is a center plus half extents on the XZ plane;
The zone check is the strict radius check `|x - cx| < hx && |z - cz| < hz`,
so a zone reproduces a proximity test bit for bit and a point exactly on an
edge is outside. A `ZoneTrigger` watches one point and reports `TriggerEdges`
(`entered`, `exited`, `fired`) per `trigger_step`. Each step also examines
the segment from the previous point to the current one: when both endpoints
are outside but the segment passes through the zone, the zone was crossed
within the tick and the step reports `entered` and `exited` together, in
that order, once each; a crossing fires like an entry (a delay-0 trigger
arms and fires, a once trigger latches; a longer delay starts its countdown,
which the same-step exit cancels). A declared teleport never counts as a
crossing. `once` triggers fire at most once ever, on the single step where
they arm while the point is inside or crossing; repeating triggers fire
every step while the point is inside and armed. `delay` counts steps after
entry before the trigger arms; leaving early cancels the countdown.

- `trigger_new(id, zone, once, delay)` — a fresh trigger, outside, not armed,
  no previous point yet.
- `trigger_step(mut t, x, z)` — advances one step with the watched point,
  examines the segment from the previous point, and returns the edges of
  this step.
- `trigger_step_teleport(mut t, x, z)` — same, but declares a teleport: the
  segment is not examined and the jump never counts as a crossing.
- `trigger_hash(t)` — state fingerprint (every field that influences the
  future — id, zone, once, delay, inside, armed, pending, latched, previous
  point — one field per mixer round, in that order).

## Objectives and rules (objectives.blood)

An `ObjectiveBook` keeps `Objective` entries (a game id and its status) in
insertion order, so a game can present them as a progression queried with
`objective_status`.
Statuses are `ObjectiveStatus.Pending`, `.Done` and `.Failed`. These
functions stay infallible (refusals are returned as `Option<ObjectiveError>`,
`.UnknownId` / `.DuplicateId`) because games call them from tick steps that
plug into `sang.proofs.replay_run`, whose step contract has no failure
channel.

- `objective_book_new()`, `objective_add(mut b, id)`,
  `objective_set(mut b, id, status)`, `objective_status(b, id)`.
- `GameRule { on_kind, objective, status }` — a simple data rule: when an
  event of kind `on_kind` is drained, the objective takes `status`.
- `rules_apply(mut b, rules, e)` — applies every matching rule in list order;
  validates the matching targets first and refuses the whole batch with
  `.Some(.UnknownId)` before anything is applied.
- `rules_drain(mut b, rules, mut q)` — drains the event queue through the
  rules in place: pops events in emission order and applies each until the
  queue is empty (the common drain both games use).
- `rules_hash(rules)` — rules fingerprint (the length, then each rule's
  kind, objective and status word in list order, one field per mixer round);
  rules are configuration, constant per run, so fold it once where the run
  fingerprint is built.
- `objective_book_hash(b)` — state fingerprint (the length, then each
  objective's id and status word in insertion order, one field per mixer
  round).

## Prefabs with variants (prefab.blood)

A `PrefabSet` holds the models and the variants of one game, resolved by
name. A `Prefab` is an entity model as data: a name and an ordered list of
`PrefabField` (name + `PrefabValue`, `.Int` or `.Float`). A `PrefabVariant`
names a base model and a list of overrides; `prefab_resolve` produces a new
`Prefab`, the base fields in order with each override replacing the value of
the field it names. Everything is data: no code is generated. Variants
reference base models only; there is no chaining. Resolution and the typed
accessors fail with `PrefabError`: `.UnknownVariant`, `.UnknownModel`,
`.UnknownField` (an override naming a field the base does not have),
`.DuplicateField` (a repeated field name in a model or in two
overrides) and `.TypeMismatch`.

- `prefab_model(set, name)` — the model by name (fails `.UnknownModel`,
  `.DuplicateField`).
- `prefab_resolve(set, name)` — the variant resolved over its base (fails
  `.UnknownVariant`, `.UnknownModel`, `.UnknownField`, `.DuplicateField`).
- `prefab_get_int(p, field)`, `prefab_get_float(p, field)` — typed accessors
  (fail `.UnknownField`, `.TypeMismatch`).

When to do without: the `proofs` example missions were tried on this
component — its three static variants (`infiltration`,
`infiltration_no_jump`, `chase`) driven through a `PrefabSet` and
`prefab_resolve` instead of the variant index. The attempt added about
fifty net lines, threaded a fallible `PrefabError` path through the
generation, run and command functions and their test call sites, and
broke a direct call in the controller proof, so it was reverted before
any output comparison. Three static variants read off an index are
simpler as plain code. `waves` is the real prefab user: its enemy kinds
genuinely vary per kind (health, move_every, damage) and are resolved
from the prefab data at state creation.

## Fingerprints, replay and copy/restore

Each component exposes a `*_hash` (`id_book_hash`, `event_queue_hash`,
`trigger_hash`, `objective_book_hash`, `rules_hash`) built on the `sang.core.base` mixer.
Every hash folds each field that influences the future one at a time, in a
fixed documented order, lengths included; no two fields share one mixer
input, so no XOR cancellation between fields is possible. A game folds
them into its `ProofHasher` with `sang.proofs.proof_hash_u64` the same way — one
field per round; immutable configuration may be folded once at the start
of every hash, if documented — and passes the resulting hash function to
`sang.proofs.replay_run` together with its step and input mapping:

```blood
fn my_hash(s: MyState) -> u64 {
    let h = sang.proofs.proof_hasher_new()
    sang.proofs.proof_hash_u64(mut h, s.tick)
    sang.proofs.proof_hash_u64(mut h, sang.game.id_book_hash(s.book))
    sang.proofs.proof_hash_u64(mut h, sang.game.event_queue_hash(s.events))
    sang.proofs.proof_hash_u64(mut h, sang.game.objective_book_hash(s.objectives))
    sang.proofs.proof_hasher_value(h)
}
```

All component state is plain data, so `.clone()` snapshots a whole game
state and restoring the clone resumes it deterministically: continuing two
clones with the same inputs gives identical fingerprint chains (tested in
the package tests and in both example games).

## Minimal example

The test `game: doc example` in `sang/game/objectives_tests.blood` mirrors
this snippet (bare in-package names there, `sang.game.` prefixes here): a
one-shot pickup zone, an event, a rule and an objective.

```blood
let book = sang.game.id_book_new()
let player = sang.game.id_create(mut book)?
let obj = sang.game.id_create(mut book)?
let zone = sang.game.TriggerZone { cx: 3.0f32, cz: -1.0f32, hx: 0.4f32, hz: 0.4f32 }
let trigger = sang.game.trigger_new(player, zone, true, 0u64)
let events = sang.game.event_queue_new(4u64)
let objectives = sang.game.objective_book_new()
let _ = sang.game.objective_add(mut objectives, obj)
let rules: Vec<sang.game.GameRule> = []
rules.push(sang.game.GameRule { on_kind: 1u32, objective: obj, status: .Done })
let edges = sang.game.trigger_step(mut trigger, 3.0f32, -1.0f32)
if edges.fired {
    let _ = sang.game.event_push(mut events, sang.game.GameEvent { kind: 1u32, source: player, target: player, value: 0u64 })
}
sang.game.rules_drain(mut objectives, rules.view_of(), mut events)
```

See also: `docs/design/game-components-inventory.md` (what each existing game
wrote before this package), the `proofs` example (Courier, converted to this
package with identical replay fingerprints) and the `waves` example (a second
command game: victory, defeat, restart, replay, first divergence and
minimization).

## When to use sang.game, when to do without

sang.game pays off when a game combines several of its components — zone
triggers, events, objectives, rules, id books — and needs them deterministic
under `sang.proofs.replay_run`: the components are pure data and their
fingerprints fold every field, so replays and save/restore keep working
without game-specific code. It also pays off when several games share the
components: Courier and waves both drain events through `rules_drain` and
fold rules with `rules_hash` instead of duplicating the loops.

For a very small game whose whole state is a handful of fields, the
components add ceremony (id books, event queues, objective books) without
buying much: plain fields, one step function and one hash function are
enough, and the replay contract of `sang.proofs` does not depend on
sang.game. The pre-conversion Courier was exactly that; its captured
fingerprints remain the equivalence proof in `proofs_tests.blood`.
