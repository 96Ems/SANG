# GPU Shadows and Timing

Directional shadow maps with PCF/PCSS filtering, contact shadows, and
GPU timestamp queries.

## Directional shadow map + PCF 3x3 — `gpu_shadow.blood`

One directional light designated *shadow-caster*; a **Depth32Float**
shadow map owned by SANG (configurable size bounded [256, 4096], default
1024), usage RenderAttachment|TextureBinding, `sampler_comparison`
(LessEqual, nearest, clamp-to-edge). A **depth-only** pass (fragment
NULL, cullMode None) is encoded **BEFORE the geometry pass** of the
G-buffer, on the same device/encoder, with the **real vertex shaders**
(forward and skinning) — the shadow follows animation. Shadow uniforms
are **separate buffers**: never overwriting the camera VP between two
passes of the same encoder.

In deferred lighting, `shadow_visibility()` reconstructs the world
position, transforms by `light_vp`, applies **normal-offset + constant
bias**, then a **manual PCF 3x3** (`textureSampleCompareLevel`, 9 taps);
the result multiplies **ONLY the caster's direct contribution** —
ambient, emissive, and other lights unchanged.

### Key functions

| Item | Signature |
|---|---|
| `gpu_shadow_set_enabled` | `(bool)` — enable/disable shadows |
| `gpu_shadow_set_caster` | `(light_index: u32)` — index of a **directional** light |
| `gpu_shadow_set_light_vp` | `(math.Mat4)` — light view-projection |
| `gpu_shadow_light_vp` | `(target, dir_to_light, distance, half_extents, near, far) -> math.Mat4` — pure, tested |
| `gpu_shadow_set_params` | `(bias, normal_offset, near, far)` — defaults **0.002 / 0.02** |
| `gpu_shadow_set_size` | `(u32)` — bounded [256, 4096], default 1024 |
| `gpu_shadow_stats` | `() -> GpuShadowStats` — draws/indices separate from color pass |

**Fail-closed explicit**: shadows requested + missing/invalid caster or
creation failure -> `gpu_last_error() == GPU_ERR_SHADOW` + clear +
non-zero exit — never silent rendering without shadow.

The map is **not recreated on screen resize** (recreations stable), only
on config change.

### Honest limits

- 1 directional caster only.
- Constant bias + normal-offset (no slope-scale).
- PCF 3x3 (PCSS below).
- Outside map -> lit.
- Point/spot shadows out of scope.

## PCSS soft shadows — `gpu_pcss.blood`

PCSS is an explicit mode `gpu_shadow_set_mode(GPU_SHADOW_MODE_PCSS)` +
`gpu_shadow_set_pcss(softness, world_per_texel, max_radius)` re-submitted
per frame. For an **orthographic** directional, penumbra is proportional
to world distance receiver->blocker x `softness` / `world_per_texel`
(= 2*extents/size, recomputed each frame) — **never** the perspective
`/zb` formula. Blocker search 4x4 grid -> average depth -> radius
`clamp(delta_d * softness / world_per_texel, 1, max)` -> variable-radius
filter on **8 FIXED disk samples**. Contact = sharp, distant blocker =
soft.

Preserved: bias/normal-offset, outside-map taps -> lit, z outside [0,1]
-> 1.0, no blocker -> exact 1.0.

## Contact shadows

Contact shadows (screen-space, under actors) are part of the shadow
system. Enable with the shadow path; they darken the ground directly
under characters and objects for grounding.

## GPU timing — `gpu_timing.blood`

Real GPU timestamps via timestamp queries.

| Item | Signature |
|---|---|
| `gpu_timing_set_enabled` | `(bool)` |
| `gpu_timing_read` | `()` — read after present, on demand |
| `gpu_timing_pass_ns` | `(pass) -> u64` — shadow/gbuffer/lighting/composite/total in ns |
| `gpu_timing_info` | `() -> GpuTimingInfo` — supported/ready/period_ns |

5 QuerySet writes + resolve **in the same encoder** as the pre-pass.
Features `TimestampQuery`+`TimestampQueryInsideEncoders` enabled by the
host **only if the adapter supports them**. Readback on the **last
resolved frame**. Requested but unsupported -> `GPU_ERR_TIMING`.

**Synchronous readback perturbs cadence** (documented): measured ns
cover 3D passes only, without UI or present — proof of operation, not
performance validation.