# Roadmap

Goal: a free, open-source (MIT) display-side frame generation and scaling tool that matches,
then beats, Lossless Scaling — built only from original code and appropriately licensed
dependencies. Primary test machine: Windows 11, RTX 4070 Laptop GPU. Must keep working on AMD
and Intel GPUs.

Status of each item lives in [PROGRESS.md](PROGRESS.md). The audit that started this plan is
[AUDIT.md](AUDIT.md). Priorities: a stable, correct rendering engine first; features after.

## Phase 1 — Audit and repair *(code complete, hardware validation pending)*

- [x] Full audit (security, build, resources, races, fake features) → AUDIT.md
- [x] Builds with MSVC again; stub-SDK check made faithful to real WRL
- [x] Upscaled output actually presented; shaders compile at runtime
- [x] Correct CAS / RCAS / Lanczos-3 / sharp bilinear; aspect-correct output modes
- [x] Frame pacer rewritten: real interpolation, x2–x8 fixed, Adaptive
- [x] Flow textures sized per preset, re-allocated on change and on window resize
- [x] Device-loss / target-close handling; no frozen overlay; no present-thread aborts
- [x] DirectML session configuration; ORT from NuGet (GitHub releases withdrawn)
- [x] Security fixes (pickle load, DLL search, profile parsing, pinned actions)
- [ ] **Windows CI build green** (needs this branch pushed)
- [ ] **On-hardware smoke test** on the RTX 4070 laptop (see PROGRESS.md checklist)

## Phase 2 — Graphics engine

Ordered by impact on image quality and latency.

1. **Motion estimation quality**
   - [x] Bidirectional flow (prev→cur and cur→prev) with forward–backward consistency → occlusion
   - [x] Proper intermediate-time positions (fixed-point solve per side instead of cur-anchored sampling)
   - [x] Outlier removal (3×3 median); [x] edge-aware (joint bilateral) smoothing guided by luma
   - [x] Multi-candidate seeding (coarse, temporal, zero, neighbours) + zero-motion search
   - Hierarchical search on a real 3–4 level pyramid; temporal flow prediction from the previous field
2. **Occlusion, ghosting and disocclusion**: [x] per-pixel side selection from convergence +
   consistency (CPU reference reproduces ground truth on the moving-square test);
   [x] GPU tests on WARP in CI (tests/gpu_tests.cpp); [ ] ghosting metric on real captured sequences
3. **HUD / text preservation**: [x] static-detail lock (pixel identical in both frames + strong
   local detail → shown unwarped), switchable; CPU + GPU tested
4. **NVIDIA Optical Flow SDK investigation** — [x] done, see [NVOFA.md](NVOFA.md); blocked on a licensing decision by the user. (RTX 40 has the OFA). The NVOFA SDK is a
   proprietary NVIDIA SDK with its own licence and a D3D11/D3D12/CUDA interface. Plan: optional,
   runtime-loaded (no hard dependency), behind a vendor check, with the compute-shader flow as
   the always-available path. Blocker: licence review before any code lands.
5. **Neural path, done properly**: D3D11→D3D12 shared textures, DirectML EP with GPU I/O binding
   (no CPU staging), a small interpolation net trained on legally obtained footage, measured
   against the flow path. Blocker: no trained model exists yet.
6. **Latency**: optional frame-latency 1 with tearing, "present as late as possible" scheduling
   from measured GPU time, Reflex-style source-side hints are *not* available to a capture tool —
   document the floor honestly
7. **Pacing**: [x] present-time feedback (DXGI frame statistics → measured refresh Hz, submit→scanout and capture→scanout latency; Adaptive FG targets the measured rate). [ ] VRR-aware cadence
8. **HDR**: [x] FP16 capture (WGC / DDA), FP16 scRGB pipeline + swap chain (GPU-tested); [x] HDR-aware RCAS (tone-mapped working space), [ ] HDR10 metadata, [ ] validation on an HDR display
9. **Multi-monitor**: [x] follow the target across monitors; [x] pick the output monitor in the UI
- **Performance-adaptive quality** (from the v0.2 list): [x] GPU-budget governor ("Auto quality") steps the flow preset down/up from measured GPU time
10. **Dual GPU**: [x] choose the processing GPU (e.g. run FlowScale on the iGPU so the game keeps the dGPU; WGC/DWM handle cross-adapter frames); [ ] measure the cross-adapter copy cost on hardware. Originally: render on dGPU, present on the iGPU-attached panel (cross-adapter copy cost
    measured), or the reverse for laptops in hybrid mode
11. **Upscalers**: [x] AMD FSR 1 EASU (MIT, vendored unmodified, GPU-tested), [x] integer scaling mode;
    evaluate xBR/ScaleFX-style pixel-art scalers
12. **Cursor mapping** for windowed games — [x] experimental virtual cursor (off by default): real cursor confined to the game, system cursor hidden, cursor drawn scaled on the output, released on Alt+Tab, restored on crash; PENDING hardware testing (incl. whether `GetCursorInfo` still reports the shape while the Magnification API hides it)

## Phase 3 — User experience

- [x] Persistent app config (`config.json`): Default profile, shortcuts, automation options
- [x] Configurable global shortcuts (click-to-rebind; unsafe/duplicate/in-use detection)
- [x] Real-time monitoring: real / generated / output FPS, latency (submit and capture→scanout),
      pacing jitter, GPU ms, **GPU utilisation (Windows GPU Engine counters, total + FlowScale)**
- [x] Recommended settings from hardware ("AUTO")
- [x] Automatic game detection + auto-start (profiled games / any borderless-fullscreen game)
- [x] Per-game profiles: auto-match on selection and on auto-start
- [x] Installer + uninstaller (Inno Setup, per-user, built in CI)
- [x] UI screenshot mode for visual checks in CI
- [ ] UI polish pass driven by CI screenshots (layout is a tall single column today)
- [ ] Profile editor (rename, match rules), import/export
- [ ] Code signing (needs a certificate — user decision), crash reporter

## Phase 4 — Testing and optimisation

- GPU correctness tests on WARP (software D3D11) in CI: scaler golden images, flow recovery on
  synthetic motion, warp t=0/t=1 identity
- Performance harness: real FPS vs generated FPS, GPU ms per pass (timestamp queries already in),
  pacing jitter, capture→present latency (external photodiode / LDAT-style for ground truth)
- Artefact metrics: PSNR/SSIM/LPIPS of generated frames against held-out real frames
- Head-to-head against a legally obtained copy of Lossless Scaling with identical captures —
  results published only from real measurements
- RTX 40 tuning (wave size, LDS tiling of SAD search, FP16 math) while keeping a portable path
