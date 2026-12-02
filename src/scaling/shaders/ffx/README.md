# AMD FidelityFX Super Resolution 1 (vendored, unmodified)

- Source: https://github.com/GPUOpen-Effects/FidelityFX-FSR, tag `v1.0.2`
  (commit `a21ffb8f6c13233ba336352bdff293894c706575`)
- Files: `ffx_a.h`, `ffx_fsr1.h` — byte-for-byte copies of `ffx-fsr/` at that commit
- License: MIT, `LICENSE-AMD-FidelityFX-FSR.txt` (must ship next to the shaders)
- Used by `../fsr_easu.hlsl` (EASU upscaling, FP32 path for Shader Model 5).
