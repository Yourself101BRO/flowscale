# Third-party notices

FlowScale's own code is MIT-licensed (see `LICENSE`). It builds on, or takes algorithmic
inspiration from, the following projects:

## Incorporated at build time

| Component | License | Use |
|---|---|---|
| [nlohmann/json](https://github.com/nlohmann/json) | MIT | Profile & settings serialization |
| [ONNX Runtime](https://onnxruntime.ai) 1.24.4, DirectML build *(optional, `FLOWSCALE_WITH_NEURAL=ON`; NuGet `Microsoft.ML.OnnxRuntime.DirectML`)* | MIT | Neural inference (experimental, not wired into the renderer yet) |
| Microsoft DirectML 1.15.4 redistributable *(optional; NuGet `Microsoft.AI.DirectML`)* | Microsoft Software License Terms for DirectML (binary redistribution permitted under its conditions; full text in `licenses\DirectML-LICENSE.txt` of the neural build). Headers/samples: MIT | GPU execution provider for ONNX Runtime on any D3D12 GPU |
| [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) `v1.0.2` — `ffx_a.h`, `ffx_fsr1.h`, vendored unmodified in `src/scaling/shaders/ffx/` | MIT (`LICENSE-AMD-FidelityFX-FSR.txt`, shipped with the shaders) | "AMD FSR 1 (EASU)" upscaler (`fsr_easu.hlsl`) |
| Windows SDK / C++/WinRT | Microsoft license | Windows.Graphics.Capture, D3D11, D2D |

## Algorithm references (original reimplementations, no source copied)

| Algorithm | Reference | License of reference | Where in FlowScale |
|---|---|---|---|
| RCAS sharpener | AMD FidelityFX Super Resolution 1.0 public documentation (limited negative-lobe idea) | MIT (AMD FidelityFX-SDK) | `scaling/shaders/rcas.hlsl` — original code from the public description |
| CAS contrast-adaptive sharpening | AMD FidelityFX CAS public docs (concept) | MIT | `scaling/shaders/cas.hlsl` — original adaptive unsharp kernel |
| Sharp bilinear | Common integer-prescale + bilinear technique (public domain formulations exist) | n/a | `scaling/shaders/sharp_bilinear.hlsl` — original code |
| Edge-adaptive upscaling concept | AMD FidelityFX EASU (concept) / NVIDIA NIS (concept) | MIT | `scaling/shaders/fs1.hlsl` — original kernel, not a port |
| RIFE video interpolation | [Practical-RIFE](https://github.com/megvii-research/ECCV2022-RIFE) paper + code | MIT (code), model weights CC-BY-4.0 | `neural/training/train_interpolator.py` — simplified architecture, trained by you |
| Block-matching optical flow | Classical literature (SAD multi-level search) | n/a | `framegen/shaders/*.hlsl` |

## Not included, on purpose

* **Lossless Scaling** — closed source. FlowScale contains none of its code or assets.
* **NVIDIA DLSS / DLSS-NG** — proprietary, NDA-gated SDK. Cannot be embedded in any third-party
  program; FlowScale uses the open NIS-class approach and its own trainable networks instead.

If you distribute FlowScale binaries, keep this file next to the executable.
