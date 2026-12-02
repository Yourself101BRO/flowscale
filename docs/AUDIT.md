# FlowScale audit — Phase 1 (2026-12-02)

Audit of the `Yourself101BRO/flowscale` fork (identical to upstream `HELLSLAYER777/FlowScale`
`45f0275`). Every finding below was found by reading the code; "Verified" says how the fix
was checked. **No item has been run on Windows hardware yet**: this machine is macOS, so
verification is limited to the stub-SDK syntax check (`scripts/syntax-check.sh`), the portable
unit tests (`tests/math_tests.cpp`), and a Windows CI build once the branch is pushed.

Legend: ✅ fixed · 🟡 partially fixed / needs hardware verification · ❌ open (in roadmap)

## A. Build / compilation

| # | Finding | Status |
|---|---|---|
| A1 | `main` does **not compile** with MSVC: `MainWindow.cpp` passes `ComPtr<T>` where `T*` is expected (30+ errors C2664/C2665; last upstream CI run failed). | ✅ `.Get()` / raw cached brushes |
| A2 | The stub SDK gave `ComPtr` an implicit `operator T*()` that real WRL does not have, so the Linux "syntax check" passed code MSVC rejects. | ✅ removed; check now reproduces the MSVC errors |
| A3 | Stub SDK lacked most APIs a correct engine needs (queries, RTVs, tearing, Factory6, Output5, WGC properties…). | ✅ added with real signatures |
| A4 | Neural syntax check and CI download ONNX Runtime from `github.com/microsoft/onnxruntime` releases, which return **404 since Nov 2026**. | ✅ switched to the official NuGet packages, SHA-256 pinned |
| A5 | Neural syntax check could not run on macOS (`-D_WIN32` breaks libc++). | ✅ force-included prelude |

## B. Rendering / presentation pipeline

| # | Finding | Status |
|---|---|---|
| B1 | **Upscaled image was never presented.** `Presenter::Present` copied the *capture-size* frame into the *monitor-size* back buffer (`CopyResource` with mismatched sizes is dropped by D3D11); the scaler output `finalTex_` was computed and discarded. | ✅ scaler output copied into the output rect |
| B2 | **No scaling shader could compile**: every scaling pass `#include`s `register_map.hlsli` but `D3DCompile` was called with no include handler → Start always failed. | ✅ `D3D_COMPILE_STANDARD_FILE_INCLUDE` |
| B3 | CAS wrote a source-size result into a monitor-size texture, then the scaler sampled the whole texture (image squeezed into a corner). | ✅ separate source-size CAS target |
| B4 | RCAS "copy back" re-ran the upscaler on the already-upscaled image with source-size constants (corrupted output). | ✅ proper ping-pong, RCAS output is final |
| B5 | CAS and RCAS **subtracted** the high-pass (blur, not sharpen); RCAS used the source texel size at output resolution. | ✅ rewritten (CAS: adaptive unsharp; RCAS: limited negative lobe per FSR1 public description) |
| B6 | "Lanczos 3" used the 2-lobe kernel. | ✅ real Lanczos-3 (+ test) |
| B7 | "Sharp bilinear" was nearest-neighbour + unsharp, not sharp bilinear. | ✅ integer-prescale + bilinear seam formulation |
| B8 | Image always **stretched** to the monitor (aspect ratio distorted); the "Scale factor" slider did nothing. | ✅ Fit / Stretch / Integer / Custom (`ScaleMath.h`, unit-tested) |
| B9 | BGRA8 used as typed-UAV target (optional on D3D11 hardware). | ✅ RGBA8 work/output textures; format support logged |
| B10 | SRVs/UAVs created and destroyed every frame; HUD rebuilt its D2D bitmap and a brush every frame. | ✅ cached |
| B11 | `ThrowIfFailed(Present)` on the present thread → uncaught exception → **process abort** on any device removal / TDR. | ✅ result codes; loop exits cleanly and UI stops |
| B12 | HDR toggle did nothing (Start always passed `tryHdr=false`). | ✅ Phase 2.7: real FP16 scRGB pipeline (GPU-tested on WARP); PENDING validation on an HDR display |

## C. Frame generation

| # | Finding | Status |
|---|---|---|
| C1 | **Frame generation produced no new frames.** The pacer computed `t` from the *previous* arrival, so on every display tick `t ≥ 1`, clamped to 1 = a copy of the newest real frame. The unit test asserted `t ≤ 1` so it passed. | ✅ new `FramePacer` (interpolates inside the newest segment, `t ∈ (0,1)`), 10 new tests incl. cadence under jitter |
| C2 | **x2/x3/x4 were labels only** — the multiplier never reached the pacer. | ✅ fixed multipliers x2–x8 + Adaptive (fill refresh / target FPS) |
| C3 | Flow grid sized before the quality preset set its step: "Performance" (16 px) ran on textures allocated for 8 px; live quality change never reallocated. | ✅ allocation follows the preset, re-allocated on change |
| C4 | Window resize: WGC pool never recreated, copies silently failed (frozen image). | ✅ pool recreated in the handler; engine re-allocates |
| C5 | Generated-FPS counter never incremented (HUD always "OFF"); source FPS from a 2-sample span. | ✅ real / generated / output FPS measured separately |
| C6 | Warp uses the cur-anchored flow sampled at the intermediate position; occlusion handling is a luma heuristic; no bidirectional consistency check. | ✅ Phase 2: bidirectional flow, fixed-point intermediate warp, round-trip occlusion test (unit-tested reference); pending hardware evaluation |
| C7 | Flow vectors were measured at each cell's top-left corner but sampled as if at the cell centre (half-cell = 4 px offset at grid 8). | ✅ measured at cell centres |

## D. Capture

| # | Finding | Status |
|---|---|---|
| D1 | Presenter window was **not excluded from capture** → Desktop Duplication on the same monitor captured FlowScale's own output (feedback loop). | ✅ `WDA_EXCLUDEFROMCAPTURE` |
| D2 | Presenter **swallowed all mouse input** (`HTCLIENT`), so the game could not be clicked. | 🟡 click-through (`WS_EX_LAYERED|TRANSPARENT`, `HTTRANSPARENT`). **Open risk:** DWM may refuse independent flip for a layered window, which would make the VRR/tearing switch ineffective and add a composition frame — check the PresentMon `PresentMode` column on hardware; if confirmed, make click-through optional or find a non-layered method. Cursor coordinate mapping for windowed games is roadmap P2 |
| D3 | WGC cursor and yellow border not configured (comment claimed "cursor excluded"). | ✅ `IsCursorCaptureEnabled(false)`, `IsBorderRequired(false)` (guarded) |
| D4 | Frame buffer returned to the WGC pool before the copy was recorded. | ✅ copy happens while the frame is held |
| D5 | Arrival time = handler time (dispatch jitter). | ✅ `SystemRelativeTime` (QPC) with sanity fallback |
| D6 | DDA: access-lost "engine will restart capture" was never implemented; HDR desktops fail with `DuplicateOutput`. | ✅ re-duplication with retry; `DuplicateOutput1` (BGRA8) |
| D7 | Desktop capture fails on hybrid laptops when the panel is on the iGPU. | ✅ falls back to WGC monitor capture |
| D8 | When the target closed, the loop exited but nobody stopped the engine → **frozen topmost window covering the screen**. | ✅ engine posts an exit message; UI stops |

## E. Concurrency / resources

| # | Finding | Status |
|---|---|---|
| E1 | UI thread read the present thread's sample rings without a lock (data race, possible crash in `std::sort`). | ✅ present thread publishes a snapshot under a mutex |
| E2 | WGC uses the device from threadpool threads while the present thread uses the immediate context; no multithread protection. | ✅ `ID3D11Multithread::SetMultithreadProtected` |
| E3 | `ApplySettings` re-created the pacer (lost timing state) on every UI change; scaler settings only applied while FG was on and a frame arrived. | ✅ versioned snapshot applied once per change |
| E4 | User-shader hot reload stat'ed the file on every frame; F5 hotkey in README did not exist. | ✅ explicit reload (Ctrl+Alt+F5) |
| E5 | Device created on the default adapter (often the iGPU on Optimus laptops). | ✅ high-performance adapter via `IDXGIFactory6` |
| E6 | The capture `IDirect3DDevice` wrapper was cached in a function-static (stale after device re-creation). | ✅ not cached |

## F. Neural engine / DirectML

| # | Finding | Status |
|---|---|---|
| F1 | DML provider looked up in `onnxruntime_providers_directml.dll`, which does not exist (DML is built into `onnxruntime.dll` of the DirectML package), loaded by bare name (DLL planting). | ✅ entry point resolved from the loaded `onnxruntime.dll` |
| F2 | The options DML was attached to were discarded; each session was created with fresh CPU-only options. | ✅ one options builder used by every session |
| F3 | DML requirements missing (`DisableMemPattern`, `ORT_SEQUENTIAL`); one `Ort::Env` per session. | ✅ |
| F4 | CI fetched the CPU-only ORT build, so DirectML could never be used. | ✅ `Microsoft.ML.OnnxRuntime.DirectML` 1.24.4 + `Microsoft.AI.DirectML` 1.15.4 |
| F6 | DirectML device index 0 = first DXGI adapter (often the iGPU on Optimus laptops), not the D3D11 device's GPU. | ❌ pick by adapter LUID when the neural path is wired in (P2) |
| F5 | **The neural engine is not connected to the renderer at all** (`NeuralEngine` is never instantiated), its API is CPU-staging based (far too slow for real time), and **no trained model ships**. | ❌ honest status: experimental, not exposed in the UI. GPU-resident integration (D3D11↔D3D12 shared textures + DML I/O binding) is roadmap P2 and needs a trained model |

## I. Found by the independent review of this branch (all fixed)

| # | Finding | Fix |
|---|---|---|
| R1 | The present loop waited on the frame-latency object and then skipped `Present` when the pacer had nothing due — the next wait then blocked for its full timeout (up to 50 ms stalls), e.g. Adaptive + Predictive with a fast source. | `FramePacer::Due()` (same arithmetic as `Tick`, unit-tested for agreement); the swapchain is only waited on when a present follows; extrapolate segments close at their last step |
| R2 | Predictive (t > 1) frames were the unwarped current frame (blend weight went negative → fallback), i.e. duplicates counted as "generated". | dedicated extrapolation branch in `warp_blend.hlsl` |
| R3 | WGC shutdown could free state while a `FrameArrived`/`Closed` handler was still running (revoke does not wait). | in-flight counter + stopping flag; `Stop()` drains handlers before freeing |
| R4 | After a resize, the first frame of the new size was dropped; a static window then stayed frozen on the old image. | frame is put back and the event re-signaled until the engine re-allocates |
| R5 | Tearing setting used for pacing even where the system can't tear. | one effective flag (`setting && TearingSupported()`) |
| R6 | Enabling FG / changing quality mid-session let the pacer interpolate before FrameGen had two frames → duplicate "generated" frames. | pacer reset whenever `FrameGen::Generation()` changes |
| R7 | A saved multiplier of 7 showed (and re-saved) as "Off". | x7 added to the list |
| R8 | (found while fixing R2) `warp_blend` blended every interpolated pixel toward the **unwarped** current frame by (1 − prev share) — ~50 % at t = 0.5 — a systematic double image of all motion. | removed; a discredited previous sample now hands its weight to the *warped* current sample |

## G. Security

| # | Finding | Status |
|---|---|---|
| G1 | `torch.load` on checkpoints without `weights_only=True` → arbitrary code execution from a malicious `.pt`. | ✅ |
| G2 | Malformed `profiles.json` threw from `get<std::string>()` at startup (crash / DoS); non-atomic saves could corrupt it. | ✅ type-checked parse, write-then-rename |
| G3 | DLL search order not restricted (current directory / PATH planting). | ✅ `SetDefaultDllDirectories(APPLICATION_DIR | SYSTEM32)` |
| G4 | GitHub Actions referenced by mutable tags, incl. third-party `ilammy/msvc-dev-cmd` and `softprops/action-gh-release` (release job has `contents: write`). | ✅ pinned to commit SHAs; CI token read-only |
| G5 | User shader name could contain path separators (`..\`). | ✅ plain file names only |
| G6 | Third-party code: nlohmann/json 3.11.3 (MIT, vcpkg-pinned), ONNX Runtime (MIT), DirectML redistributable (Microsoft license — redistribution terms must be listed in `THIRD_PARTY_NOTICES.md` before shipping a neural build). | 🟡 notices to update before release |

## H. Fake or non-functional features (complete list at audit time)

1. Frame generation x2/x3/x4 (C1, C2) — now real, pending hardware validation.
2. Upscaling output (B1, B2) — now real, pending hardware validation.
3. Scale factor slider (B8) — now real.
4. HDR toggle (B12) — removed from UI until implemented.
5. Neural upscaling / neural frame generation (F5) — not functional; documented as experimental.
6. "Generated FPS" HUD value (C5) — now measured.
7. F5 user-shader hot reload (E4) — now Ctrl+Alt+F5.
8. User-shader selection — selecting "User shader" always failed (no way to pick a file) — now lists `shaders\user\*.hlsl`.
9. Per-game profile auto-match — `ProfileStore::Match` existed but was never called — now runs on target selection.
10. "Predictive motion" — extrapolated from a pacer that never interpolated; now a real zero-latency extrapolation mode.
