# sang.anim.graph — runtime animation graph

Package `sang/anim/graph/` (namespace `sang.anim.graph`, deps `sang.assets.gltf`
and `math`, no caps). Pure CPU and deterministic: no clock, no randomness,
same inputs give the same f32 bits. Refs #3 point 15.

The graph holds the animation state of one character: a current clip node, an
optional fade to a target node and the fade elapsed time. Poses are evaluated
through `sang.assets.gltf` (`glb_rigged_scene_pose_clip_at`,
`glb_rigged_scene_pose_blend_clips` and `glb_rigged_scene_pose_blend3_clips`):
the graph adds state and timing, not a second pose blender. The keyframed
cutscene layer (`sang.scene.cine`) stays a separate, time-driven evaluator.

## Types

- `AnimNode` — one graph node: `clip` (index in the rigged scene), `time`
  (seconds, looped into `[0, duration)`), `duration` (clip length) and
  `cycle` (walk cycle length in seconds; 0 means the node is not a walk clip).
  A zero or non-finite `duration` is sanitized to 0 and forces `time` to 0.
- `AnimTransition` — a fade request: target node `to` and `duration` in
  seconds; <= 0 or non-finite switches instantly.
- `AnimGraph` — the state: `from`, `to`, `elapsed`, `duration`,
  `blending`, plus the frozen pre-blend `pre_to`, `pre_weight`, `has_pre`.
  When `blending` is false, `from` and `to` are equal and
  `elapsed`/`duration` are 0. When `has_pre` is true, an interrupted fade
  is frozen: the source pose is `lerp(from, pre_to, pre_weight)` and the
  active fade blends from that frozen pose toward `to`.

## Functions

- `anim_graph_new(node)` — single sanitized node, no transition.
- `anim_graph_start(graph, transition)` — starts a fade. While a fade runs,
  the interrupted fade is frozen as a pre-blend (`from`, `pre_to`,
  `pre_weight`) and the new fade starts from that frozen pose, so the visible
  pose is continuous across the retarget (no jump). Between two walk clips the
  target time is locked to the source phase immediately. Only one pre-blend
  level is kept: a second retarget during a pre-blend fade changes the active
  target but keeps the same frozen source, which can still jump (documented
  limit: no unbounded nesting, no per-frame allocation).
- `anim_graph_step(graph, dt)` — advances by `dt` seconds; a non-finite or
  negative `dt` is ignored explicitly (state unchanged). While fading between
  two walk clips the target time is re-locked to the source phase on every step
  (common phase), so the feet of both clips stay synchronized during the whole
  fade instead of drifting apart when the cycle durations differ. When a
  pre-blend is frozen, its two nodes keep advancing and stay phase-locked;
  only the pre-blend weight is frozen. On completion the target becomes the
  current node and the pre-blend is dropped.
- `anim_graph_blend(graph)` — active fade weight in `[0,1]`; 0 when not
  blending; non-finite values give 0 (explicit ignore). When `has_pre` is
  true this is the weight of the active fade only; the frozen pre-blend weight
  is stored separately in `pre_weight`.
- `anim_walk_phase(node)` — walk phase in `[0,1)`; 0 when the node is not a
  walk clip.
- `anim_graph_pose(graph, scene)` — while fading with a frozen pre-blend, the
  three-clip blend `lerp(lerp(from, pre_to, pre_weight), to, blend)`; while
  fading without a pre-blend, the blended pose of the two clips; otherwise the
  single clip pose. glTF errors propagate.
- `anim_graph_hash(graph)` — FNV-1a fingerprint folding every field that
  influences the future, one by one, in a fixed order (same pattern as
  `sang.move.controller.move_state_hash`), including the pre-blend fields.

Non-finite inputs are ignored explicitly (documented on each function) and
never produce NaN. A timing-only benchmark (`graph_bench_tests.blood`, tag
`bench`, skipped by CI plans) measures the step and pose cost for
100 characters.
