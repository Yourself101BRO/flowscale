# Investigation: NVIDIA hardware optical flow (OFA) — 2026-12-02

Goal: use the Optical Flow Accelerator in RTX 40-series GPUs (the user's RTX 4070 Laptop) as an
optional flow backend, keeping the compute-shader flow as the always-available path for
AMD / Intel / older NVIDIA GPUs.

## What the hardware and API offer (from NVIDIA's documentation)

- Runtime: the application loads the optical-flow runtime shipped **with the NVIDIA display
  driver** (`nvofapi64.dll`) and calls `NvOFAPICreateInstanceD3D11` (D3D11), a D3D12 equivalent,
  or `NvOFAPICreateInstanceCuda` to get a function table. Nothing extra to install for users.
  ([Programming Guide](https://docs.nvidia.com/video-technologies/optical-flow-sdk/nvofa-programming-guide/index.html))
- Output grid: chosen with `NV_OF_INIT_PARAMS::outGridSize`. 4×4 on Turing/Ampere/Ada; **2×2
  and 1×1 on Ampere and Ada**. ([Application Note](https://docs.nvidia.com/video-technologies/optical-flow-sdk/nvofa-application-note/index.html))
  FlowScale's shader flow uses an 8×8 / 16×16 grid, so OFA could give 4–64× denser fields.
- External hints (`hintGridSize`) can seed the search — FlowScale's temporal field could be fed in.
- SDK 5.0 requires driver R525 or newer.
- Older forum reports say early SDK versions computed 4×4 internally and upsampled for smaller
  grids; whether that still holds on Ada must be **measured**, not assumed.

## Licensing — the deciding constraint

| Route | Headers | Licence | Status |
|---|---|---|---|
| **A. D3D11 interface** (`nvOpticalFlowD3D11.h`) | Only in the full SDK download from developer.nvidia.com | NVIDIA SDK licence agreement, behind a developer account | **Not verified** — needs the user to download the SDK and accept NVIDIA's terms; terms must then be checked for open-source redistribution of the header |
| **B. CUDA interface** (`nvOpticalFlowCommon.h`, `nvOpticalFlowCuda.h`) | Public: [github.com/NVIDIA/NVIDIAOpticalFlowSDK](https://github.com/NVIDIA/NVIDIAOpticalFlowSDK) (commit `edb50da`, 2020) | **BSD-3-Clause** (compatible with FlowScale's MIT) | Usable, but needs D3D11↔CUDA interop through the CUDA *driver* API (`nvcuda.dll`, ships with the driver; the `cuda.h` header comes from the CUDA Toolkit under NVIDIA's EULA) and is the 2020 (2.0-era) API surface |

No NVIDIA SDK code has been added to FlowScale.

## Integration design (either route)

1. Runtime-load the OFA DLL only on NVIDIA adapters (`DXGI_ADAPTER_DESC1::VendorId == 0x10DE`);
   any failure → keep the compute path. No hard dependency, no crash on other vendors.
2. Input: the full-res luma textures FrameGen already builds (`YChain::full`, R8) — OFA accepts
   grayscale input.
3. Output: OFA's S10.5 fixed-point `int16` vectors → a tiny conversion shader into FlowScale's
   `R16G16_FLOAT` fields (source px), both directions (two OFA executions), then the existing
   median + bilateral + occlusion-aware warp run unchanged.
4. Grid: request 4×4 (all RTX); the warp's `FlowAt()` already handles any grid step.
5. Validation: the existing GPU tests (translation recovery, moving square) can run with the OFA
   backend on the user's hardware (`fs_gpu_tests --hardware`); CI (WARP) keeps testing the
   compute path.

## Decision needed from the user

- **Route A**: download Optical Flow SDK 5.x with your NVIDIA developer account and accept the
  licence yourself (I can't accept licence terms on your behalf), then I review the header
  licence for redistribution in an open-source repo.
- **Route B**: approve depending on the CUDA driver API (users need nothing extra; building
  needs the CUDA Toolkit headers).
- Either way, the value has to be **measured** on the RTX 4070 (quality vs the compute path,
  GPU time) before it becomes a default.
