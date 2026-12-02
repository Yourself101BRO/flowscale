# Progress log

Rule: an item is **done** only when it was verified the way stated. "PENDING" means the check
has not been run yet. Benchmarks are never estimated — only measured numbers go here.

## Verification status

| Check | Status | How |
|---|---|---|
| GPU tests on WARP (real HLSL passes, `tests/gpu_tests.cpp`) | see session log (CI runs) | `ctest` in Windows CI |
| Portable unit tests (pacer, geometry, flow/sampler math) | ✅ pass (macOS, 2026-12-02) | `cmake --build` + `fs_math_tests` |
| Windows TU syntax check, standard + neural (stub SDK + real ORT 1.24.4 headers) | ✅ pass (macOS, 2026-12-02) | `bash scripts/syntax-check.sh --neural` |
| MSVC build on GitHub Actions (standard + neural) | ✅ pass (run 46926456454, commit 5db5c38) | CI: build, unit tests, smoke checks, packaging; artifacts FlowScale-win64 / FlowScale-win64-neural |
| HLSL compiles (cs_5_0) | ✅ pass in CI with `fxc` (same compiler as runtime D3DCompile), runtime layout staged | CI shader step |
| On-hardware smoke test (RTX 4070 laptop) | PENDING | checklist below |
| Performance numbers | NONE YET | nothing measured — none published |

## On-hardware smoke test checklist (Phase 1 exit)

Run the CI artifact `FlowScale-win64.zip` on the RTX 4070 laptop:

1. Log shows the dGPU adapter name and `typedUAV RGBA8=1`.
2. Windowed game at 1280×720 → Fit mode fills the screen with correct aspect, black bars.
3. Each algorithm (Nearest, Bilinear, Sharp Bilinear, Lanczos 3, FS1) shows a sharp, unshifted image; CAS/RCAS sliders visibly sharpen.
4. Clicking on the overlay reaches the game (click-through).
5. FG x2 on a 60 fps game: HUD shows REAL ≈ 60, GENERATED ≈ +60, out ≈ 120 (on a ≥120 Hz panel); motion visibly smoother.
6. x3/x4, Adaptive: GENERATED tracks the multiplier / refresh rate.
7. Resize the game window while running → image recovers within a second.
8. Close the game → overlay disappears, status says "target closed".
9. "Entire monitor (desktop)" target → no feedback loop.
10. VRR switch on a G-Sync panel → no crash; note latency HUD values with it on/off.

Record results (pass/fail + HUD numbers + log excerpt) in the session log below.

## Session log

### 2026-12-02 — Phase 1 audit and foundation repair (branch `phase1/foundation-repair`)

- Audited the whole repository → [AUDIT.md](AUDIT.md) (8 sections, every finding with status).
- Fixed MSVC compile errors; made the stub ComPtr match real WRL so the Linux check catches them.
- Rewrote the frame pacer (`src/core/PacerMath.h`) and its tests; FG now interpolates, with
  x2–x8 and Adaptive modes.
- Rewrote the present path: scaled output is presented into an aspect-correct rect; click-through,
  capture-excluded presenter; VRR/tearing; device-loss handling; GPU timestamp timing.
- Rewrote scaler chain and CAS/RCAS/Lanczos-3/sharp-bilinear shaders; fixed shader `#include`.
- WGC: resize handling, cursor/border, QPC timestamps, safe frame handoff, monitor capture.
  DDA: access-lost recovery, `DuplicateOutput1`. New capture factory with hybrid-GPU fallback.
- Thread-safe stats; real/generated/output FPS, latency p50/p95, pacing jitter, GPU ms.
- DirectML session config fixed; ORT now from NuGet (GitHub release assets were withdrawn
  Nov 2026), SHA-256 pinned.
- Security: `torch.load(weights_only=True)`, DLL search order, robust profile parsing + atomic
  save, SHA-pinned GitHub Actions, read-only CI token, user-shader path validation.
- Independent code review of the branch found 7 defects (swapchain-slot stall, predictive
  frames being duplicates, WGC shutdown race, frozen image after resize, tearing flag, FG/pacer
  desync, x7 setting) — all fixed (AUDIT.md section I). While fixing them, found and removed a
  systematic ghosting blend in `warp_blend.hlsl` (R8).
- CI now compiles every shader with `fxc /T cs_5_0` before building.
- Not done (blocked on hardware / CI): MSVC build, HLSL compile, smoke test, measurements.
- CI round-trip: shader step caught a layout-only include issue in the user template (fixed by
  staging the runtime layout); MSVC then compiled every TU; the only link error was a
  pre-existing duplicate manifest (fixed with `/MANIFEST:NO`). Run 46926456454 is fully green.
- Next: on-hardware smoke test (user); Phase 2 item 1 (bidirectional flow + occlusion) started.

### 2026-12-02 — Phase 2, item 1: bidirectional flow + occlusion reasoning

- CPU reference `fs::flow::InterpolateBidirectional` (FlowMath.h): per-side fixed-point solve,
  convergence + forward/backward round-trip trust. Test scene: textured 16×16 square moving
  8 px over textured background, exact flows. Measured MAE vs ground truth away from 1-px edge
  bands (single-channel, values 0..1):

  | t | bidirectional (new) | single-flow (old) |
  |---|---|---|
  | 0.25 | 0.0000 | 0.0095 |
  | 0.50 | 0.0000 | 0.0112 |
  | 0.75 | 0.0000 | 0.0047 |

  (Synthetic, exact-flow test of the warp/occlusion logic only — not a measure of real-game
  quality, which also depends on flow estimation.)
- GPU: forward + backward flow per real frame (2× coarse/refine, + 3×3 median per field, median
  network tested against `std::nth_element`), flow measured at cell centres (was top-left: a
  half-cell offset), `warp_blend.hlsl` rewritten to mirror the reference.
- CI run 46927952090 (commit 377be93): standard + neural build, tests and packaging green;
  all 14 shaders compile with fxc cs_5_0 with zero warnings.
- Cost: flow estimation now runs twice per real frame. GPU ms is reported in the HUD
  (`+ x ms flow`) — **not measured yet** on hardware.

### 2026-12-02 — Phase 2.2–2.3 and the GPU test suite

**GPU test suite (WARP, in CI).** `fs_gpu_tests` runs the real shaders on the Windows software
rasterizer. What its first runs found and what was fixed (each number is from a CI log):

| Finding (CI run) | Measured | Fix |
|---|---|---|
| RCAS overshoot (46930011052) | [0.149, 0.851] on a [0.2, 0.8] edge | kept FSR-style bounded overshoot; a local clamp made RCAS a no-op (max step 0.204 with/without, run 46930752422). Test bounds overshoot ≤ 15 % of the edge: measured 8 % |
| Static frames not reproduced (46930011052) | max error 0.133 at t = 0.5 | sub-pixel fit skipped on exact matches → max error 0.00000 (46931426508) |
| Flow on fine texture (46930752422) | (6,3) shift: 13/448 cells; GPU coarse == CPU emulation 640/640 (algorithm limit, not a shader bug) | multi-candidate seeding + always searching around zero motion (result: next run) |
| HUD lock false positive (46930752422) | t = 0 error 0.188 inside moving texture | RGB comparison → 0.00000 (46931426508) |

Measured on WARP, run 46931426508: scalers bit-exact on identity / integer / constant tests;
moving square (16 px) MAE vs ground truth away from edges 0.0006 / 0.0001 / 0.0010 at
t = 0.25 / 0.5 / 0.75 vs cross-fade 0.0107 / 0.0096 / 0.0111; HUD region MAE 0.2023 (lock off)
→ 0.0000 (lock on). Synthetic scenes only — not real-game quality numbers.

**Phase 2.2 — HUD / text lock** (switch "Protect HUD / text", default on). CPU test: HUD MAE
0.377 → 0.000 with moving background unchanged. Known trade-off: a tiny, fast object that
crosses a detailed static area within one frame interval can be suppressed there.

**Phase 2.3 — edge-aware flow smoothing** (joint bilateral after the median). CPU test (median
then bilateral, 1 px jitter + 5 % outliers): EPE object 0.709 → 0.404 px, background
0.579 → 0.297 px, boundary cells 0.957 → 0.521 px.

GPU cost of the added passes: **not measured** (needs hardware; the HUD shows it).

### 2026-12-02 — Phase 2.3 follow-ups, 2.4, 2.5, scanout feedback

- **Flow robustness.** On the white-noise (6,3) translation the GPU went from 13/448 cells (single
  coarse seed) → 165 (multi-candidate seeds + zero search) → 99 (full-res stage + plain bilateral
  spread surviving outliers) → **446/448 backward, 445/448 forward cells** (anti-aliased
  [1 3 3 1] pyramid, outlier-safe bilateral with a flow-similarity term, zero sweep at full res;
  CI runs 46932715328 and 46933406156, 29/29 GPU checks). Same run: moving square MAE away
  from edges 0.0007 / 0.0001 / 0.0010 vs cross-fade 0.0107 / 0.0096 / 0.0111 (t = 0.25 / 0.5 /
  0.75); HUD region 0.1098 → 0.0000 with the lock. CPU test: a surviving 3×3 outlier cluster spreads into its ring without the
  similarity term (ring EPE 6.052 px) but not with it (0.273 px).
- **Phase 2.4 — Auto quality** (GPU-budget governor, default on): FlowScale's measured GPU time is
  kept under 25 % of wall-clock GPU time by stepping the preset; unit-tested hysteresis.
- **Scanout feedback:** DXGI frame statistics → measured refresh rate and capture→scanout latency
  (HUD: "capture→screen"); Adaptive FG targets the measured rate. Unit-tested on a simulated
  143.98 Hz display. On hardware: PENDING (depends on the OS reporting statistics for a
  windowed flip-model swap chain; the HUD falls back to submit latency otherwise).
- **Phase 2.5 — Multi-monitor:** output monitor picker; follow-the-game restarts output on the
  monitor the game moved to. PENDING hardware check.
- CI now runs ctest verbosely so GPU measurements are in every log.

### 2026-12-02 — FSR 1, NVIDIA OFA investigation, virtual cursor

- **AMD FSR 1 (EASU)** upscaler: AMD's headers vendored unmodified (v1.0.2, MIT). CI run
  46933628565: compiles with fxc, constant colour preserved exactly, 3× gradient max error
  0.0039 (one 8-bit step, same as bilinear / Lanczos / FS1); 34/34 GPU checks.
- **NVIDIA Optical Flow Accelerator**: investigated, see [NVOFA.md](NVOFA.md). Public headers are
  BSD-3 but CUDA-only; the D3D11 header needs the SDK download + NVIDIA licence acceptance.
  **Blocked on a decision by the user** (route A or B in NVOFA.md).
- **Virtual cursor** (experimental, off by default) for windowed games; mapping math unit-tested;
  released automatically on Alt+Tab and on crash. Runtime behaviour PENDING hardware testing.

### 2026-12-02 — Phase 2.7: HDR

- FP16 scRGB end to end when "HDR output" is on and the output monitor is in Windows HDR mode
  (detected via `IDXGIOutput6::GetDesc1`); otherwise SDR. GPU tests on WARP cover FP16 scaling
  (constant 3.5 through four scalers) and FP16 frame generation (highlight 4.5 preserved,
  t = 1 exact). On an HDR display: PENDING.
- CI run 46934367258 (HDR): FP16 constant 3.5 exact through Bilinear / Lanczos-3 / FS1 / FSR 1;
  FP16 frame generation keeps the 4.5 highlight (peak 4.500), t = 1 max error 0.0001; 49/49.
- CI run 46934588257 (processing-GPU choice + HDR-aware RCAS): FP16 RCAS on a 1.0 → 4.0 edge
  gives [0.714, 5.164] (linear overshoot 39 % of the step, ≈ 4 % of range in the tone-mapped
  space where it sharpens — visual check on an HDR display PENDING); constant 3.5 max error
  0.002; 52/52 GPU checks.

### Phase 2 status (end of 2026-12-02)

Done and CI-verified (WARP + MSVC): bidirectional occlusion-aware frame generation; anti-aliased
pyramid + multi-candidate / full-res / median / bilateral flow; HUD lock; x2–x8 + Adaptive +
predictive pacing; Auto quality governor; scanout feedback; FSR 1; HDR end to end; multi-monitor;
processing-GPU choice; virtual cursor (experimental).

Blocked on the user: NVIDIA OFA route ([NVOFA.md](NVOFA.md)); neural FG (needs a trained model
and approval to build the D3D12/DirectML interop). Needs the user's hardware: everything marked
PENDING above (GPU cost, real latency, VRR with the click-through window, HDR look, cursor).

### 2026-12-02 — Phase 3

- 3.1 persistent config + configurable shortcuts (CI 46935038030 green, 52/52).
- 3.2 GPU utilisation monitor, 3.3 AUTO recommended settings: first MSVC run failed
  (`PDH_MORE_DATA` is in `pdhmsg.h`; the stub had it in `pdh.h`) → fixed in `7bfb893`.
  **Note:** `7bfb893` also contains Phase 3.4 (automatic game detection + auto-start); its
  intended separate commit came out empty and the history was not rewritten after pushing.
- 3.5 installer (Inno Setup 6.7.1, per-user, uninstaller asks before deleting settings).
- UI screenshot mode (`--ui-screenshot`), run in CI for visual checks.
- All pure logic (shortcut text, GPU counter aggregation, recommendations, game detection,
  auto-start policy, PNG encoder) is unit-tested; Windows-side behaviour of 3.2 / 3.4 / 3.5 is
  PENDING on real hardware.

### 2026-12-02 — UI polish driven by CI screenshots

`FlowScale.exe --ui-screenshot ui.png` renders every settings tab to `ui-0/1/2.png`; CI uploads
them (artifact `ui-screenshot`). First real look at the UI found and fixed:

| Screenshot (run) | Problem | Fix |
|---|---|---|
| 46935748200 | All seven dropdowns invisible (D2D paint covered the native controls) | `WS_CLIPCHILDREN` |
| 46935748200 | Window 970 px tall, cut off on a 768 px screen | TARGET + three tabs, 562 px |
| 46935748200 | Button labels off-centre; legend text wrapping | centred format; shorter label |
| 46937064878 | Brown control backgrounds (RGB vs GDI BGR) and white control frames | `Gdi()` colour conversion; `DarkMode_CFD` theme |
| 46937064878 | Tab panels repeated the tab name; stale overlay label | titles removed, label updated |
