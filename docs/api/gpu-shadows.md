# GPU Shadows: Directional Shadow Map + PCF, PCSS, GPU Timings

Directional shadow mapping with PCF 3x3 filtering, optional PCSS soft
shadows, and GPU timestamp queries.

## Directional shadow map + PCF 3x3 — `gpu_shadow.blood`, `gpu_renderer.c`

Viewer flag `--shadows`, **combined with `--hdr-pbr`** (refused alone).
Without it, all forward/skinning/HDR paths are strictly unchanged —
proven **byte-for-byte**: the `hdr-all` PNG with shadows OFF regenerated
with the shadow-enabled binary is SHA-256-identical to the pre-shadow
reference (asserted in `scripts/verify`).

**Architecture**: ONE directional light designated *shadow-caster*; a
**Depth32Float** shadow map owned by SANG (configurable size bounded
[256, 4096], default 1024), usage RenderAttachment|TextureBinding,
`sampler_comparison` (LessEqual, nearest, clamp-to-edge). A **depth-only**
pass (fragment NULL, cullMode None) is encoded **BEFORE the G-buffer
geometry pass**, on the same device/encoder, with the **real R1 vertex
shaders** (`vs_main`) and R2 (4-influence skinning + per-instance
palettes) — the shadow therefore follows the animation. Shadow uniforms
are **separate buffers** (`shadow_uni_buf` 128 B layout `SangGpuFrame`
with `view_proj = light_vp` + `shadow_params_buf` 96 B): never overwrite
the camera VP between two passes of the same encoder. In deferred
lighting, `shadow_visibility()` reconstructs the world position as in
the HDR path, transforms it by `light_vp`, applies **normal-offset +
constant bias**, then a **manual 3x3 PCF** (`textureSampleCompareLevel`,
9 taps); the result multiplies **ONLY the caster's direct contribution**
— ambient, emissive and other lights unchanged (probes outside shadow
bit-identical on/off).

**Light camera**: explicit orthographic built by the pure function
`gpu_shadow_light_vp(target, dir_toward_light, distance, half_extents,
near, far)` (`math.Mat4.look_at_rh` + `orthographic_rh_zo`, up = Y unless
|dir.y| > 0.99 -> X, degenerate -> IDENTITY) — tested against
**independent Python f64 values** (16 column-major floats, tol 1e-6).

| Item | Signature |
|---|---|
| `gpu_shadow_set_enabled` | `(on: bool) needs { GpuHost }` |
| `gpu_shadow_set_caster` | `(index: u64)` — index in the `GpuLight` table; must designate a directional (`params.x == 1.0`) |
| `gpu_shadow_set_light_vp` | `(m: [f32; 16])` — typically `gpu_shadow_light_vp(...)`, re-submitted every frame |
| `gpu_shadow_set_params` | `(bias: f32, normal_offset: f32, near: f32, far: f32)` — constant bias + normal-offset in depth/world units; invalid (bias < 0, near >= far) ignored, defaults kept |
| `gpu_shadow_set_size` | `(size: u64)` — bounded [256, 4096], **out-of-bounds ignored** (default 1024 kept); a size change mid-session **recreates** the map (counter `recreations`) |
| `gpu_shadow_stats` | `() -> GpuShadowStats` (`@derive(Copy)`, 8 fields: shadow_draws, shadow_indices, size, recreations, ready, enabled, caster, error) — stats **SEPARATE** from the color pass |
| `gpu_shadow_debug_read` | `() -> [u64; 27]` — staged state read back word for word (light_vp 16 + params 4 + params2 4 + enabled/caster/size 3), layout proven by test |
| `gpu_shadow_light_vp` | pure, see above |
| `gpu_shadow_coord` | `(light_vp, world_point) -> Option<(u, v, z)>` — pure, tested vs Python |
| `gpu_shadow_pcf3x3` / `gpu_shadow_pcf3x3_uv` | pure — tested mirror of the WGSL; `*_uv` handles **edges**: each tap outside [0,1] contributes **1.0 (lit)**, never clamp-to-edge reusing the edge depth; `z_ref` outside [0,1] after bias -> 1.0 |
| Constants | `GPU_DEBUG_SHADOW_MAP = 8`, `GPU_DEBUG_SHADOW_VIS = 9` (debug views `--hdr-debug shadow-map` / `shadow-vis`), `GPU_SHADOW_SIZE_DEFAULT/MIN/MAX` = 1024/256/4096, `GPU_ERR_SHADOW = 10` |

**Default bias justified by measurement** (sweep in `scripts/verify`,
image ROI metric on the lit ground vs shadows-off reference): constant
bias **0.002** + normal-offset **0.02**. At normal-offset 0: **100%** of
lit ground bytes differ (max delta 62) — massive acne; 0.005: 49.8%;
**0.02: 0 differing byte (clean)**. At offset 0.02, bias 0.05: the
contact probe **detaches** (back to the shadows-off value =
peter-panning) and the shadow ROI shrinks (24.0% -> 23.0%); offset 0.2:
21.4%. The default sits in the measured clean zone, 25x below the
peter-panning threshold, with contact still shadowed.

**Explicit failure (visible fail-closed)**: if `--shadows` is requested
and the caster is absent/non-directional or map creation fails, the
pre-pass sets `last_error = GPU_ERR_SHADOW (10)`, encodes a **clear** and
aborts BEFORE the uploads; the viewer prints `FAILED (shadows requested
but shadow error=10...)` and exits with **code 6**. Never a silent
render without shadows when they are requested. The "dummy" bind group
(visibility 1.0) exists only when shadows are OFF.

**Stats and bytes**: `gpu.shadow draws=2 indices=11862` (1 merged R1 draw
+ 1 instanced R2 draw, same indices as the color pass), counted
**separately** from color draws. `bytes_frame`: **+240** when the shadow
pass runs (128 frame shadow + 112 params shadow since PCSS — `params3`
16 B for PCSS; **+224** with 96 B before PCSS) — HDR demo scene:
4064 + 240 = **4304**. The shadow map is **not recreated on screen
resize** (proven: `recreations` stays 1 across
640x480->800x600->640x480->24x16->640x480); it is recreated only on
explicit config change (step 6 of `--hdr-resize-demo`: size 1024->2048
-> `recreations` 1->2).

**Measured proofs** (`scripts/verify`, all asserting): probes in shadow
darkened on vs off (shadow_a (139,144,155)->(50,63,85), shadow_b
(125,127,132)->(14,17,24), contact (157,167,182)->(93,113,143)); probes
outside shadow, emissive (1,245,252) and tonemapped background (206)
**bit-identical**; moved light (`key_moved`): shadow_a becomes lit again
((50,63,85)->(122,123,128) ~= lit_a) — the shadow changes side; PCF at
edges: `--shadow-extents 0.3` -> shadow_b outside frustum lit
**bit-exact** off value; bias sweep above; resize above; native
`--hdr-pbr --shadows --run-ms 3000`: presents == attempts (~1750/3 s),
draws 4 color + 2 shadow, bytes_frame 4304, ~585 fps / ~1.71 ms per
frame wall (no GPU timestamps without the timing feature); measured
shadow cost vs off: ~630 -> ~585 fps (-7%), +240 bytes/frame. Captures
inspected (`out/hdr/`): shadow-off/on (crisp cast shadow on the right,
contact at the feet), shadow-key-moved (shadow on the left), shadow-map
(ground diamond seen from the light + silhouette), shadow-vis (black
shadow silhouette), shadow-vis at `--shadow-time 0.0` vs `0.9`
**different** (animation drives the shadow), shadow-acne (acne moire on
the whole ground), shadow-peterpan (shadow detached from the feet),
shadow-default (clean ground, attached shadow).

**Honest limits**: **single** directional caster (no point/spot
shadows); **constant bias + normal-offset** (no slope-scale); **manual
PCF 3x3** (PCSS is a separate explicit mode, see below); outside shadow
map or `z_ref` outside [0,1] -> **lit** (documented safe behavior, no
NaN); no recreation on screen resize (by design); no GPU timestamps
without the timing feature (GPU time unmeasured); the map's GPU memory
(4 MiB at 1024^2) does not appear in CPU RSS; out-of-bounds size silently
ignored on the C side (the viewer warns); `wgpuQueueWriteBuffer` cannot
change a uniform between two passes of the same encoder — hence the
separate shadow buffers.

## Directional PCSS + GPU timestamps — `gpu_pcss.blood`, `gpu_timing.blood`, `gpu_renderer.c`

Two additions **enabled only by explicit flag**; without them, the shadow
paths are strictly unchanged — proven **byte-for-byte** in
`scripts/verify` (shadows-off and PCF shadow-on references unchanged).

**Directional PCSS** (`--shadow-pcss`, combined with `--hdr-pbr
--shadows`): the PCF 3x3 mode remains the **default**; PCSS is an
explicit mode (`gpu_shadow_set_mode(GPU_SHADOW_MODE_PCSS)`). For an
**orthographic** directional light, penumbra is proportional to the
**world receiver-to-blocker distance** x `softness` (= tan of the source
half-angle, 0.01 ~= 0.573 deg), converted to texels by `monde_par_texel`
(= 2*half_extents / shadow_size, recomputed every frame) — **never** the
perspective `(zr-zb)/zb` formula of a point light. Chain: blocker search
on a **4x4 grid** within the square of radius `max_radius` (taps outside
the map ignored, not blockers) -> **average** blocker depth -> radius
`clamp(delta_d_world * softness / monde_par_texel, 1.0, max_radius)` ->
variable-radius filtering on **8 FIXED disk samples** (`gpu_pcss_disk`) —
**quality is NOT configurable** (8 fixed samples, assumed and
documented). Contact (near blocker) = minimal crisp radius; distant
blocker = softer shadow. Preserved behaviors: normal-offset/bias, taps
outside map -> **lit**, `z_ref` outside [0,1] -> 1.0, **no blocker ->
exact visibility 1.0**. The WGSL dispatches PCSS by early-return at the
top of `shadow_visibility` — the PCF code below is **textually
identical**. Proofs: pure maths tested against independent Python f64
(`gpu_pcss_tests.blood`, measured transition widths 2/5/13 texels
contact/mid/far); synthetic GPU lab (`--shadow-lab
[--shadow-lab-height f]`): PCF=1 probe vs PCSS=6 probes transition at
h=1.2, PCSS contact=0 at h=0.15; GPU clear zones vs Python 131/131
exact.

| Item | Signature |
|---|---|
| `gpu_shadow_set_mode` | `(mode: u64)` — `GPU_SHADOW_MODE_PCF`=0 (default) / `GPU_SHADOW_MODE_PCSS`=1 |
| `gpu_shadow_set_pcss` | `(softness: f32, monde_par_texel: f32, max_radius_texels: f32)` — re-submitted every frame by the viewer |
| `gpu_shadow_pcss_radius_texels` | pure — radius in texels (ortho formula above), bounds [1.0, max] |
| `gpu_shadow_pcss_blocker_search` | pure — `(average_blocker_depth, count)` over a region's depths |
| `gpu_shadow_pcss_filter` / `gpu_shadow_pcss_visibility` | pure — tested mirror of the WGSL (full visibility: search + radius + filter) |
| `gpu_pcss_disk` | pure — `(x, y)` of the i-th disk sample (8 fixed) |
| Constants | `GPU_PCSS_MIN_RADIUS_TEXELS`=1.0, `GPU_PCSS_DISK_COUNT`=8, `GPU_PCSS_SEARCH_GRID`=4; `SangGpuShadow` extended to **112 B** (`params3` offset 96: mode, softness, monde_par_texel, max_radius); `gpu_shadow_debug_read` returns **31 words** (earlier positions 0-26 preserved) |
| Viewer flags | `--shadow-pcss`, `--shadow-softness <f>` (default 0.01), `--shadow-max-radius <f>`, `--shadow-lab [--shadow-lab-height <f>]` |

**Real GPU timestamps** (`--gpu-timings`, with windowed `--hdr-pbr`): the
ui host device enables `TimestampQuery` + `TimestampQueryInsideEncoders`
features **only if the adapter supports them** (minimal conditional
vendor change in `vendor/ui/linux/wgpu_linux.c`, documented in
`vendor/NOTICE.md`). Renderer side: Timestamp QuerySet (one write at
the start of the pre-pass, one after each pass, `GPU_TIMING_TICKS` = 11 in
total) + ResolveQuerySet **in the same encoder**, skipped for a pre-pass
that failed half-way;
`wgpuQueueGetTimestampPeriod` (1.0 ns/tick on the dev machine). Readback
is **on demand, AFTER present**, on the **last resolved frame** —
temporary MapRead buffer + heap wait at 2 refs (proven `SangMapWait`
pattern, no UAF on late callback); ticks are **validated in order
t0<=t1<=...<=t9 and period>0 BEFORE** setting `last_valid` (otherwise
`last_error=TIMING`, return 0) — never a silent u64 underflow.
`period==0` => unsupported; `set_enabled(true)` before device init
without the features => `last_error=TIMING` at init and the viewer exits
non-zero. **Synchronous readback perturbs pacing** (documented): the
numbers measure the GPU time of the 3D passes, **without the UI pass or
present**; no FPS promise. Robust frame-pacing stats: later work.

| Item | Signature |
|---|---|
| `gpu_timing_set_enabled` | `(on: bool) needs { GpuHost }` |
| `gpu_timing_info` | `() -> GpuTimingInfo` (supported, ready, period_ns, last_valid) |
| `gpu_timing_read` | `() -> bool` — readback of the last resolved frame (after present) |
| `gpu_timing_pass_ns` | `() -> GpuTimingPassNs` (shadow_ns, gbuffer_ns, ssao_ns, lighting_ns, reflect_ns, fx_ns, bloom_ns, composite_ns, fxaa_ns, upscale_ns, total_ns); a pass that did not run reads about 0 |
| `gpu_timing_durations_ns` | `(ticks: [u64], period_ns: f32) -> GpuTimingPassNs`, **pure**; **anti-underflow guard**: wrong tick count, unordered ticks or period<=0 -> all zero |
| `gpu_timing_percentile` | pure — nearest-rank percentile on a sorted copy |
| Constants | `GPU_ERR_TIMING = 11`, `GPU_TIMING_TICKS = 11` |

**Honest limits**: PCSS = **8 fixed samples, non-configurable quality**;
no point/spot shadows, no area lights, no glow/GI/SSR; timestamps =
proof of operation + samples (measured p50 median ~1.7-2.1 ms total
depending on machine load), **not** a performance validation — wall FPS
is sensitive to machine CPU load; debug readback perturbs pacing.

## Contact shadows

Screen-space contact shadows darken creases and contact points at close
range where the shadow map resolution is insufficient. See
`contact_shadow.blood` and the viewer flag `--contact-shadows`. The
effect is applied in the deferred lighting pass as an additional
visibility term on the direct contribution, using the depth buffer
(no extra geometry pass). Exact parameters and measured proofs are
defined in the module's own tests; consult `sang/contact_shadow.blood`
for the authoritative signatures.