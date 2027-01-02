# sang.anim.graph — runtime animation graph

Package `sang/anim/graph/` (namespace `sang.anim.graph`, deps `sang.assets.gltf`
and `math`, no caps). Pure CPU and deterministic: no clock, no randomness,
same inputs give the same f32 bits. Refs #3 point 15.

The graph holds the animation state of one character: a current clip node, an
optional fade to a target node and the fade elapsed time. Poses are evaluated
through `sang.assets.gltf` (`glb_rigged_scene_pose_clip_at`,
`glb_rigged_scene_pose_blend_clips` and `glb_rigged_scene_pose_from_capture`):
the graph adds state and timing, not a second pose blender. The keyframed
cutscene layer (`sang.scene.cine`) stays a separate, time-driven evaluator.

## Types

- `AnimNode` — one graph node: `clip` (index in the rigged scene), `time`
  (seconds, looped into `[0, duration)`), `duration` (clip length) and
  `cycle` (walk cycle length in seconds; 0 means the node is not a walk clip).
  A zero or non-finite `duration` is sanitized to 0 and forces `time` to 0.
- `AnimTransition` — a fade request: target node `to` and `duration` in
  seconds; <= 0 or non-finite switches instantly.
- `AnimGraph` — the state: `from`, `to`, `elapsed`, `duration`, `blending`,
  plus `capture: Vec<GlbLocals>`. When `blending` is false, `from` and `to`
  are equal and `elapsed`/`duration` are 0. When `capture` is non-empty, the
  source pose is the captured snapshot (one `GlbLocals` per scene node)
  instead of the `from` clip; the active fade blends from the capture toward
  `to`. Not `Copy`: the capture owns a `Vec`.

## Functions

- `anim_graph_new(node)` — single sanitized node, no transition.
- `anim_graph_start(graph, transition, scene)` — starts a fade. While a fade
  runs, the visible blended pose is captured once as a snapshot (one
  allocation per change, none per frame) and the new fade blends from that
  capture toward the new target, so the visible pose is continuous across
  every retarget, including chains of retargets. Between two walk clips the
  target time is locked to the source phase immediately. Takes the rigged
  scene to evaluate the capture; glTF errors propagate.
- `anim_graph_step(mut graph, dt)` — advances the graph in place by `dt`
  seconds; a non-finite or negative `dt` is ignored explicitly (state
  unchanged). While fading between two walk clips the target time is
  re-locked to the source phase on every step (common phase). When a capture
  is active, the capture is not touched (frozen snapshot, no clone, no
  allocation per frame); it is only cleared when the fade completes. `from`
  keeps advancing as the walk-phase reference. On completion the target
  becomes the current node.
- `anim_graph_blend(graph)` — active fade weight in `[0,1]`; 0 when not
  blending; non-finite values give 0 (explicit ignore).
- `anim_walk_phase(node)` — walk phase in `[0,1)`; 0 when the node is not a
  walk clip.
- `anim_graph_pose(graph, scene)` — when a capture is active,
  `lerp(capture, to, blend)`; while fading without a capture, the blended
  pose of the two clips; otherwise the single clip pose. glTF errors
  propagate.
- `anim_graph_hash(graph)` — FNV-1a fingerprint folding every field that
  influences the future, one by one, in a fixed order, including the capture
  contents element by element.

Non-finite inputs are ignored explicitly (documented on each function) and
never produce NaN. A timing-only benchmark (`graph_bench_tests.blood`, tag
`bench`, skipped by CI plans) measures the step and pose cost for
100 characters.
