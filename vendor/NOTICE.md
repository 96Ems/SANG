# Vendored Blood dependencies

The `abi`, `math`, `ui`, `ui.authority`, `ui.doc`, `ui.handoff`, `ui.render_plan`, `ui.tokens` and `verify` directories come from the official Blood packages.

- Source: https://github.com/anomalyco/blood
- Tag: `v0.0.19`
- Commit: `2d107f137191b2c89b36998034017627a48fbf34`
- License: MIT, see `LICENSE`.
- Origin: eight packages fetched and verified by the initial `package.lock`; `verify` extracted from the Git archive of the same tag to satisfy the `test_deps` of `ui`.

`image` comes from the same repository at tag `v0.0.23` (`pkg/image`), sources unmodified. Its tests, fixtures and C ABI subpackage (`cabi`) are left out: they weigh 2 MB and are run upstream. To update it, extract `pkg/image` from the new tag and remove the same files.

## Local adaptations

### Blood `0.0.23` compatibility

Blood `0.0.23` refuses direct reads of a `priv` field outside its package (`sealed_field_read`). The following minimal adaptations, aligned with the official `pkg/ui` package `v0.0.23`, were applied to the `v0.0.19` copies without replacing the packages or the host Linux patches:

- `ui.doc/contract.blood`: added the public borrowed accessor `Document.text(doc) -> view str from { doc }` (same API as `v0.0.23`).
- `ui/editor.blood` and `ui/routing/ephemera.blood`: reads of `doc.text` / `doc.rev` go through the public functions `Document.text()`, `Document.rev()` and `Document.len()`.
- `ui/s_tier_input_tests.blood`, `ui/engine_v2_integration_tests.blood` and `ui/engine_v2_review_tests.blood`: same public calls in assertions, as in `pkg/ui` `v0.0.23`.
- `ui/engine_render_tests.blood`: the assertion on `Fence.serial` (private field of `ui.render_plan` in `0.0.23`) is replaced by `complete(first) && !complete(first)`, the same fix as in `pkg/ui` `v0.0.23`.

These changes remain compatible with Blood `0.0.19`. Validation performed with `0.0.23` and `0.0.19`: `./scripts/blood check`, `./scripts/blood test --release sang`, `./scripts/blood lint sang` and `./scripts/blood build sang_viewer.main --release -o out/sang-viewer`.

The nine vendored `package.blood` files are **identical to the official manifests**: no custom `batches` is declared in them. Blood's default batches (package sources, `*_tests.blood` tests excluded from build) work as-is, including when the package is mounted in a nested workspace or as a submodule (e.g. `consumer/vendor/sang`). The host C `c_sources` are relative to the package and unchanged. Do not reintroduce workspace-root-specific paths (like `vendor/ui/*.blood`) in these manifests: that would break nested reuse.

### Canvas triangle overflow counting (aligned with official `pkg/ui` `v0.0.26`)

`ui/canvas.blood`: past `CTX_TRIS` (128), `Ctx.tri` abandoned the extra triangles silently while strokes past `CTX_STROKES` were counted in `Ctx.dropped`, so an overflowing shape could be drawn half with no signal (seen in a downstream game: robots drawn without head or body). Aligned with the official `pkg/ui` `v0.0.26`, which fixed the same point after this `v0.0.19` copy was taken: an unculled triangle past `CTX_TRIS` now increments `Ctx.dropped` like a stroke past `CTX_STROKES`, `canvas_finish` preserves the count on `Rec.dropped`, and a new public accessor `Ctx.dropped(c) -> u64` lets an application read it. `CTX_TRIS` stays 128: the limit comes from the inline `[ui.engine.TriInst; 128]` array inside the stack-allocated `Copy` `Ctx` (~30.5 KB), each slot costing 80 bytes (`TriInst` 64 + clip `Rect` 16), so raising it would tax every canvas painter; `View.tris` (unbounded `Vec`) already serves larger meshes. Emission under the limit is unchanged. Tests: `ui/canvas_dropped_tests.blood`, portable (no window, GPU or platform shell).

The `pkg/ui` Linux host also contains a local presentation patch, necessary on this machine:

- `linux/wgpu_linux.c`: automatic presentation mode selection (**mailbox**, then **immediate**, then **FIFO**) based on capabilities; override `UI_LINUX_PRESENT_MODE=auto|fifo|fifo-relaxed|mailbox|immediate` with fallback to a supported mode; reconfiguration after `WGPUSurfaceGetCurrentTextureStatus_Timeout`; optional profiling via `UI_LINUX_PROFILE=1`.
- `linux/wgpu_linux.c`: triangle budget raised from 4096 to **65536** for multi-entity scenes (Cyborg + mobs); any excess remains bounded but now produces an explicit `triangle budget exceeded` warning instead of silent truncation.
- `linux/ui_linux.h`, `linux/shell_linux.h`, `linux/shell_linux.c`, `linux/wayland_linux.c` and `linux/x11_linux.c`: propagation of the chosen mode in `UiSurface`/`LinuxShell` and removal of the Wayland frame callback wait outside FIFO/FIFO-relaxed.
- `linux/ui_linux.h`, `linux/wgpu_linux.c`, `linux/shell_linux.c`: **generic pre-pass hook** `UiLinuxPrePass` / `ui_gpu_pre_next` / `blood_linux_pre_next`. Generic application hook, with no knowledge of SANG: called once per presented frame, after target acquire and command encoder creation, **before** the UI render pass, on the same device/encoder/target view (all borrowed for the call), with the target format passed as parameter (`target_format`) so the caller's pipeline is compatible. While a pre-pass is armed, the UI pass does `loadOp Load` instead of `Clear` (the hook content remains visible under the UI; the hook owns the clear of what it draws). Persistent until replacement (NULL disarms), works headless **and** windowed (unlike `UiLinuxPostPass`, headless-only and called after the UI). `blood_ui_adopt` disarms the hook like the post-pass. Without an armed hook, behavior is strictly unchanged. Corresponding host tests in `linux_shell_tests.blood`.
- `linux/wgpu_linux.c`: **conditional GPU timestamp features**. The `WGPUDeviceDescriptor` now requests `TimestampQuery` (standard WebGPU feature) + `TimestampQueryInsideEncoders` (native wgpu-native feature required by `wgpuCommandEncoderWriteTimestamp` in wgpu-native 29) **only when the adapter supports both** (`wgpuAdapterHasFeature`); otherwise the device is created without these features, previous behavior strictly preserved. Generic host change (no knowledge of SANG): it allows any caller to measure GPU passes via QuerySet/resolve; callers detect support via `wgpuDeviceHasFeature` and fail explicitly if timestamps are requested but absent. Without a timestamp caller, no behavior or rendering change.
- `linux/wgpu_linux.c`: **conditional `RG11B10UfloatRenderable`**. Requested only when the adapter supports it, for the compact SANG G-buffer; callers check `wgpuDeviceHasFeature`. No effect on UI rendering.
- `linux/text_linux.c`: wrapped-line breaking records a trailing space before testing its advance, so the space after a fitting word remains the break opportunity when that space crosses the box.
- `linux/wgpu_linux.c`: the measure-width cache key includes the normalized scale as well as the rounded pixel size, preventing a logical width from being reused at a different scale.
- `text_wrap_test.c`, `text_measure_test.c` and `linux_shell_tests.blood`: regression coverage compares measured and native line breaks at scales 0.8, 1.0, 1.2 and 1.6, and checks cache invalidation at 1.01.

The reason is a FIFO acquire stall with the NVIDIA 580.178.04 driver, reproduced independently of Blood with `vkcube` 1.4.370.0 on Wayland and XCB. Mailbox works on Wayland; immediate is the XCB fallback. Measurement details are in `docs/SPIKE.md`.

These changes are local to the workspace. The `.blood/pkgs` cache was not modified, the FFI sandbox was not disabled and GNU inline assembly was not re-enabled.

Required validation after any host change:

```sh
./scripts/verify         # check + release tests of the sang package + lint + assets + viewers
./scripts/verify-host    # 27 plain Linux host tests + 27 with BLOOD_RT_SCRUB=1
```

## Why local dependencies

Blood `0.0.23` confines external FFI packages to their own directory and adds `-fno-gnu-inline-asm`. The `pkg/ui` Linux host uses precisely the ELF `.deplibs` asm to declare its optional libraries. An external dependency cannot compile this host without circumventing the sandbox.

The same sources are mounted here as local workspace members. This preserves the guards for real external packages and avoids modifying the `.blood/pkgs` cache or adding flags that would disable the protection.

Do not edit these copies for application changes. To update Blood, replace all directories from the new official tag, reapply the presentation patch if still necessary (without reintroducing root-path `batches`), update this notice and re-run the gate.

## Windows host adaptation (branch windows)

- `ui/win/wgpu_win.c` (new): wgpu-native GPU host for Windows (D3D12 backend), compiled in place of `win/d3d12_win.c` (which stays in the repo as the reference D3D12 host). Headless offscreen target (BGRA8UnormSrgb) plus the generic app pre-pass hook, so the sang renderer (`sang/platform/gpu/gpu_rhi.c` + the Blood `gpu_*` modules, forwarded by `sang/platform/window/gpu_window_win.c`) renders its 3D pass through wgpu/dx12 exactly like on Linux; device features, readback and the bundled PNG encoder mirror `ui/linux/wgpu_linux.c` so Linux and Windows captures are byte-comparable. Not yet implemented (lot 5), failing loudly: windowed surfaces (HWND/DComp create returns NULL with a stderr message) and UI primitive drawing (a frame submitting primitives is refused with a stderr message and no submit).
- `ui/win/shell_win.c`: exports `blood_linux_pre_next` for real (arms `ui_gpu_pre_next` on the wgpu host; NULL disarms). The authoritative signature is declared in `sang/platform/window/gpu_window.h` (typedef `SangPrePassFn`), forwarded by `sang/platform/window/gpu_window_win.c`, and mirrored in `ui/win/ui_win.h` (typedef `UiWinPrePass`). The hook keeps its historical `blood_linux_*` prefix for now (a neutral `blood_ui_*` rename is future cleanup; both are allowlisted by the package FFI symbols).
- `ui/package.blood`: the Windows link compiles `win/wgpu_win.c` instead of `win/d3d12_win.c` and adds `.ci-wgpu/include`, `.ci-wgpu/lib` and `wgpu_native` (CI copies the SHA-256-verified wgpu-native tree there; a local Windows build must provide it the same way).
- `sang/platform/gpu/package.blood`: the Windows link compiles `gpu_rhi.c` against the `.ci-wgpu` tree (the CI copies wgpu-native into `sang/platform/gpu/.ci-wgpu` as well as `sang/.ci-wgpu`, `vendor/ui/.ci-wgpu` and the staging directories), with `wgpu_native` and `ole32` libs. `sang/platform/window/package.blood` compiles `gpu_window_win.c`. `sang/package.blood` keeps `gamepad_host.c` and `gamepad_win.c`. `sang/platform/audio/package.blood`: the Windows link compiles `audio_host.c`, `audio_device_wasapi.c` (WASAPI shared mode, 48 kHz float stereo, event-driven buffer, default-device change; open fails cleanly with no device or a non-48 kHz mix format and the host falls back to null mode) and `ogg_vorbis.c` against the pinned official libogg/libvorbis sources vendored in `sang/platform/audio/vendor` (see below), plus `ole32` for COM. `audio_device_none.c` stays in the repo as the documented no-implementation stub for future ports (docs/ARCHITECTURE.md) but is no longer compiled. The Linux link uses system asound/vorbis.

## Vendored Ogg/Vorbis sources (Windows audio lot)

`sang/platform/audio/vendor/libogg` and `sang/platform/audio/vendor/libvorbis` are the official Xiph.Org
Foundation releases, unmodified, compiled by the Windows link only (Linux
keeps its system libogg/libvorbis/libvorbisfile):

- libogg 1.3.6 — https://downloads.xiph.org/releases/ogg/libogg-1.3.6.tar.gz
  SHA-256 `83e6704730683d004d20e21b8f7f55dcb3383cdf84c0daedf30bde175f774638`
- libvorbis 1.3.7 — https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.gz
  SHA-256 `0e982409a9c3fc82ee06e08205b1355e5c6aa4c36bca58146ef399621b0ce5ab`

Only the library source set of the official `lib/Makefile.am`
(`libvorbis_la_SOURCES` + `vorbisfile.c`) is vendored, with the headers they
include; `psytune.c`, `tone.c` and `barkmel.c` are not part of that set.
Versions, SHA-256 and scope are also pinned in `sang/vendor/README.md`.
The upstream AUTHORS files are not vendored (contributor email addresses,
refused by the public-repository hygiene control); the copyright notices
required by the licenses are retained in the COPYING files below.

License of libogg (full text, also in `sang/vendor/libogg/COPYING`):

```
Copyright (c) 2002, Xiph.org Foundation

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

- Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.

- Redistributions in binary form must reproduce the above copyright
notice, this list of conditions and the following disclaimer in the
documentation and/or other materials provided with the distribution.

- Neither the name of the Xiph.org Foundation nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION
OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

License of libvorbis (full text, also in `sang/vendor/libvorbis/COPYING`):

```
Copyright (c) 2002-2020 Xiph.org Foundation

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

- Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.

- Redistributions in binary form must reproduce the above copyright
notice, this list of conditions and the following disclaimer in the
documentation and/or other materials provided with the distribution.

- Neither the name of the Xiph.org Foundation nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION
OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## Ported code from bloodshot (MIT)

The following files are ports or derivatives of code from **bloodshot**,
copyright (c) 2026 Anomaly, licensed under the MIT License:

- Source: https://github.com/anomalyco/bloodshot (commit
  `a4ad8321fb685638162e38f2cd6b572f6c2b6d7e`)
- License: MIT, see the bloodshot repository LICENSE file.

Ported files (evaluation reimplemented in pure Blood, no dependency on the
original package layout):

- `sang/scene/cine/cine_ease.blood` — easing curves vocabulary and
  evaluation, ported from `src/core/ease.blood`. The cubic-bezier solver
  uses a fixed-iteration Newton + bisection scheme reimplemented for SANG.
- `sang/env/procgen/procgen_spline.blood` — natural C2 cubic splines with centripetal knot
  spacing (open and closed) with arc-length resampling, ported from
  `src/geometry/mesh/spline3d.blood` (spline and arc-length parts only;
  Gaussian smoothing and rounded-rect/arch paths are not ported).
- `sang/env/procgen/procgen_spline_tests.blood` — tests ported from
  `src/geometry/mesh/spline3d_tests.blood`.

`sang/env/procgen/procgen_tube.blood` and `procgen_tube_tests.blood` are
original SANG work inspired by the spline port (tube sweeping with
parallel-transport frames).

MIT License text (from bloodshot):

```
MIT License

Copyright (c) 2026 Anomaly

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
