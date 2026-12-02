# Architecture

FlowScale is a display-side scaling + frame generation pipeline: it never injects into a game.
It watches a window, and renders a processed stream into its own borderless topmost window.

```
                                   (present thread owns the D3D11 immediate context)
┌──────────┐  frames   ┌───────────────┐   ┌────────────────────────────────────────────┐
│  Game /  ├──────────►│  Capture       │   │              Present thread                │
│  Video   │  (GPU)    │  WGC per-window│──►│ 1. waitable swapchain tick (display cadence)│
│  player  │           │  DDA per-screen│   │ 2. Pacer: Real or Generated(t) this tick?   │
└──────────┘           └───────────────┘   │ 3. Real → copy newest frame, update history │
                                           │ 4. ScalerChain (compute) → final texture    │
                                           │ 5. FrameGen flow passes  (Generated ticks)  │
                                           │ 6. HUD (D2D) → Present()                    │
                                           └───────────────┬────────────────────────────┘
                                                           ▼
                                              borderless flip-model swapchain
```

## Pipeline stages

### 1. Capture — `src/capture/`
Two interchangeable backends behind `ICapture`:

* **WGCCapture** — `Windows.Graphics.Capture` (per-window, hardware cursor excluded,
  free-threaded frame pool). This is the default for game windows; it is the same public API
  class that OBS uses. Frames arrive on a threadpool thread; the callback only stores the
  surface reference + QPC timestamp — no D3D calls happen on that thread.
* **DDACapture** — DXGI Desktop Duplication for full-monitor targets or pre-19041 systems.
  Polled (non-blocking, 0 ms timeout) from the present thread each tick.

Both deliver textures on the FlowScale D3D11 device, so frames never round-trip through system
memory.

### 2. Scaler chain — `src/scaling/`
Compute passes, each following one binding contract
(`t0 = source SRV, u0 = destination UAV, cb0 = { srcSize, dstSize, params }`):

`[optional CAS pre-sharpen] → [scale pass] → [optional RCAS post-sharpen]`

Shipped scale passes: `nearest`, `bilinear`, `sharp_bilinear`, `lanczos3`, `fs1`
(edge-adaptive, our own kernel). Any `.hlsl` that follows the contract can be dropped into
`shaders\user\` and reloaded with Ctrl+Alt+F5 — see [SHADERS.md](SHADERS.md).

### 3. Frame generation — `src/framegen/`
Flow-based interpolation, no ML required. On every real frame:

1. `rgba_to_y` → `downsample2x` ×2 — luma pyramid (full, 1/2, 1/4).
2. For **both directions** — backward (cur → prev, on cur cells) and forward (prev → cur, on
   prev cells):
   `flow_coarse` (SAD block search at 1/4 res, measured at cell centres) →
   `flow_refine` (1/2 res, seeded, parabola sub-pixel) →
   `flow_median` (3×3 component-wise median: removes isolated wrong vectors).
3. `warp_blend` (per generated tick) — for each output pixel at time *t*, solve where its
   content came from on each side by fixed-point iteration (`p + (1−t)·F_b(p) = x`,
   `q + t·F_f(q) = x`), then weight each side by **convergence** (small residual) and
   **forward/backward consistency** (the motion round-trips → content visible in both
   frames). This is the occlusion reasoning: covering objects win over what they cover,
   revealed background wins over a smeared copy of the object that left. The CPU reference
   `fs::flow::InterpolateBidirectional` is unit-tested against exact ground truth.

Quality presets map to grid step / pyramid depth / search radius:

| Preset | Grid (src px) | Pyramid | Search radius | Sub-pixel |
|---|---|---|---|---|
| Performance | 16 | 1/4 | 12 | no |
| Balanced | 8 | 1/4 + 1/2 | 12 / 5 | yes |
| Quality | 8 | 1/4 + 1/2 | 16 / 6 | yes |

### 4. Neural engine (experimental) — `src/neural/`
Compiled with `FLOWSCALE_WITH_NEURAL=ON`. ONNX Runtime (DirectML EP, CPU fallback) is
configured correctly, but the engine is **not connected to the render loop yet** and no model
ships — see AUDIT.md F5 and ROADMAP Phase 2.

### 5. Pacing — `src/core/PacerMath.h`
When real frame *k* arrives, the segment *k-1 → k* is presented as *M* outputs: output *i*
(1..M) at `a_k + (i-1)·S/M` with interpolation position `t = i/M`; output *M* is the real frame
*k*. *S* is the smoothed source interval (EMA, discontinuities such as pauses are detected and
shown as real frames, never interpolated across). Modes:

* **Fixed xM** (M = 2..8): the schedule above.
* **Adaptive**: the display clock drives presents (one per refresh, or per 1/target with VRR),
  `t = (now − a_k)/S + 1/M_eff`, `M_eff = target_Hz · S`.
* **Predictive**: the real frame is shown on arrival, later outputs extrapolate (`t ∈ (1, 1.5]`).
* **Off**: each real frame is presented once, as soon as it arrives.

Late present opportunities skip steps rather than queueing them, so a slow frame never causes a
burst of catch-up presents.

### 6. Presentation — `src/gfx/Presenter.cpp`
Borderless `WS_POPUP` window covering the target monitor: topmost, **click-through**
(`WS_EX_LAYERED | WS_EX_TRANSPARENT`, `HTTRANSPARENT`) and **excluded from screen capture**
(`WDA_EXCLUDEFROMCAPTURE`, so Desktop Duplication never sees FlowScale's own output). Flip-
discard RGBA8 swapchain, waitable object with **max frame latency = 1**, `ALLOW_TEARING` when
the system supports it (VRR switch). Each present clears the back buffer and copies the scaled
image into the output rectangle (Fit / Stretch / Integer / Custom, `src/core/ScaleMath.h`).
HDR (setting on + Windows HDR on for that monitor): the swap chain is R16G16B16A16_FLOAT in
linear scRGB, capture is FP16, scaling and frame generation run in RGBA16F and keep values above
1.0; motion is estimated on a perceptual luma; RCAS sharpens in a tone-mapped space x/(1+x) and maps back.

## Threading model

| Thread | Owns | Never touches |
|---|---|---|
| UI thread | Win32 windows (main + presenter), hotkeys, profiles; creates GPU resources in `Engine::Start` before the present thread exists | the immediate context while running |
| Capture (WGC threadpool) | Newest frame reference + QPC timestamp; signals an event | the immediate context |
| Present | Immediate context, swapchain, all passes, GPU timers, stats rings | Win32 message pump |

Communication: versioned settings snapshot under a mutex (UI → present), a one-slot "newest
frame" inbox plus an auto-reset event (capture → present), a published HudState under a mutex
(present → UI/HUD), a posted `kMsgEngineExited` when the loop ends on its own, and
`std::stop_token` for shutdown. The device has D3D11 multithread protection enabled because WGC
uses it from its threadpool.

## Latency (measured, not estimated)

```
game renders ──► compositor ──► capture arrives ──► present thread ──► scanout
                                t_arrive (QPC)      submit (QPC)
```

The HUD reports `present submitted − arrival of the newest real frame used` as p50/p95, plus
GPU time per presented frame and per optical-flow pass from D3D11 timestamp queries. By
construction, interpolation adds `(M-1)/M` of a source interval (x2 at 60 fps: ≈ 8.3 ms) on top
of capture and display latency; predictive mode adds none. Real end-to-end numbers will be
recorded in PROGRESS.md once measured on hardware.

## Why per-window capture + topmost window

This is the Lossless Scaling trick, and it is public API surface: the game keeps rendering in
a (possibly minimized or occluded) window; we capture it directly and present our processed
copy fullscreen. No hooks, no driver installs, works with any renderer that produces a window.
