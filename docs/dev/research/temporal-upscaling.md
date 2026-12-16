Research note written on 2026-12-16 for the rendering work described in MODERN_RENDERING.md. Figures marked [E] are estimates; measure before relying on them.

# Temporal upscaling (TAAU): state of the art and implementation details

Legend: **[V]** = verified in a source (code or documentation, see the list at the end); **[E]** = the author's estimate or recommendation; **[M]** = from memory of the public code, not re-checked line by line during this research.

## 1. FSR 2.x: the passes, in order

| # | Pass (FSR 2.2) | Resolution | Role | Main outputs |
|---|---|---|---|---|
| 1 | Luminance pyramid (SPD) | render → 1x1 | current luminance (½ render) + 1x1 auto exposure | R16F mips, R32F 1x1 |
| 2 | Reconstruct & dilate | render | 3x3: keeps the **closest depth** and **that pixel's motion vector**; reprojects depth into the previous frame with an atomic min/max (estimated previous depth) | dilated depth R32F, dilated vectors R16G16F (NDC), prev. depth R32_UINT |
| 3 | Depth clip | render | disocclusion mask (Akeley separation), adjusted color in YCoCg (A = disocclusion), dilated reactive masks | RGBA16F, RG8 |
| 4 | Create locks | render | "locks" on fine details (wires, fences): luminance test over 3x3 | R8 (display) |
| 5 | Reproject & accumulate | **display** | approximated Lanczos-2 over 4x4, YCoCg box, history rectification, luminance instability, blending | RGBA16F history (display) |
| 6 | RCAS (optional) | display | robust sharpening: 5-sample cross, limited by noise | output |

[V] FSR2 README. FSR 3.1 reorganizes this into 8 passes [V]: Prepare Inputs → Luminance Pyramid → **Shading Change Pyramid** (½ render, R16G16F) → Shading Change (R8) → Prepare Reactivity (dilated RGBA8 mask + new locks) → **Luma Instability** (compares 4 frames of luminance history, RGBA16F) → Accumulate → RCAS. Major change in 3.1 [V]: locks **no longer persist**; they must be recreated every frame (less ghosting), and the current state lives in the history alpha. Independent reviews are divided: less shimmering when stationary, but TechPowerUp observes **more** trailing on small flying objects (snow, dust) than with FSR 2.2 [V].

**Published cost** (DX12, without RCAS) [V]: 4K Quality = 0.7 ms (RX 7900 XTX), 1.2 ms (6800 XT), 2.0 ms (6700 XT), 5.4 ms (RX 590); 1080p Quality = 0.2 ms (7900 XTX). FSR 3.1 memory [V]: 61 MB at 1080p Quality, 218 MB at 4K Quality. FSR 3.1 is "slightly slower than 3.0" [V].
[E] For this project (1080p–1440p, mid-range GPU): 0.4–1.2 ms; an in-house version reduced to 3 passes: 0.3–0.8 ms.

### Details worth reusing
- **Dilation** [V]: over 3x3, take the sample with the closest depth (beware of reversed Z: "closest" = max value) and use **its** motion vector. This prevents edges from "sticking" to the background.
- **Disocclusion** [V] (`ffx_fsr2_depth_clip.h`):
  ```
  Ksep = 1.37e-5 ; Kfov = |corner| / |center|  (frustum geometry)
  requiredSep = Ksep * Kfov * halfViewportWidth * depth
  for each neighbor (2x2 bilinear): d += pow(saturate(requiredSep / |Δdepth|), power) * w
  power = lerp(1, 3, resolutionFactor)
  disocclusion = saturate(1 - d / Σw)
  ```
  Δdepth = difference between the current depth and the **reprojected** previous depth, in linear view depth.
- **Motion divergence** [V]: if the vectors in the 3x3 diverge from the center, `saturate(1 - min(dot)) * saturate(vmax/0.01)` → reactivity is increased.
- **Approximated Lanczos-2** [M] (inherited from EASU, FSR 1):
  ```
  float L2sq(float x2){ x2 = min(x2, 4.0);
    float a = 0.4*x2 - 1.0, b = 0.25*x2 - 1.0;
    return (25.0/16.0*a*a - (25.0/16.0 - 1.0)) * (b*b); }
  ```
  The offset is multiplied by a "kernel bias" [V]: `max = min(1.99, f(ratio))*(1-reactive)`, `min = max(1, (1+max)*0.3)`, interpolated according to disocclusion/reactivity (wider kernel = blurrier when there is no history).
- **Neighborhood box** [V]: built during sampling, Gaussian weight `exp(b * d²)` with `b = lerp(-2, -3, saturate(hrVelocity/50))`, then a **variance** box (mean ± k·σ, Salvi). The box widens with `max(disocclusion, mask, saturate(hrVelocity/20))`.
- **Accumulation** [V] (`ffx_fsr2_accumulate.h`):
  ```
  hrVelocity = length(mv * displaySize)            // display pixels per frame
  base = 1.0 * exists * (1 - reactive) * (1 - disocclusion)
  base = min(base, lerp(base, wLanczos*10, max(wasMovingBefore, saturate(hrVelocity*10))))
  base = min(base, lerp(base, wLanczos,    saturate(hrVelocity/20)))
  accum (per channel) accumulated; alpha = wLanczos / accum ; hist = lerp(hist, current, alpha)
  accumulation floor of 0.1 when the history is rejected
  ```
  In other words: when stationary, the history accumulates up to ~1/alpha frames; from 1/10 of a pixel of velocity, the weight is capped at the local Lanczos weight (the new sample weighs heavily); at 20 px/frame, the current frame is trusted almost entirely.
- **HDR compression** [V]: `Tonemap(c) = c / (1 + max(r,g,b))`, inverse `c / max(eps, 1 - max(r,g,b))`, identical to ours. It is applied only with the HDR flag; input is expected in **linear**.
- **Luminance instability** [V]: luminance quantized to 1/255, 4-frame history; if the sign of the change alternates while the box is large (`pow(saturate(size/0.1), 6)`), the pixel is marked "unstable" and accumulates more (anti-shimmer for high-contrast textures). Disabled by the reactive/T&C mask.
- **Locks** [V]: the remaining lifetime (R) decreases by `duration/jitterLength` per frame; the luminance at creation (G) is used to detect a lighting change that invalidates the lock. A locked pixel escapes color clamping.

## 2. Formulas

- **Jitter** [V]: Halton(2,3), length `ceil(8 * n²)` where `n = display/render` per axis. 1.5x → 18; 1.7x → 23; 2x → 32; 3x → 72. For our 50–67 %: **18 to 32 phases**. Our 8-position Halton is no longer enough: each display pixel must receive at least ~8 samples. Offsets in render pixels, in [-0.5; 0.5], converted to NDC with `2*j/renderSize` (watch the sign of Y under Vulkan).
- **Mip bias** [V]: `log2(render/display) - 1.0` → -1.58 (1.5x), -2.0 (2x). [E] The original PS2 textures are small: clamp the bias (`max(bias, -2)`) and test on high-contrast textures (track edges, checkerboards, signs); a less aggressive bias (-1 to -1.5) reduces shimmering at the cost of some blur. Do not apply it to UI textures or lookup tables.
- **Motion vectors** [V]: without jitter, in render pixels (FSR accepts a `motionVectorScale`); stored as 16-bit internally, so providing more precision is pointless.
- **Reset** [V]: `reset` flag on the first frame after a camera cut.

## 3. Mobile variants

| | Arm ASR | SGSR 2 (Qualcomm) |
|---|---|---|
| Based on | FSR 2 v2.2.2 [V] | own design, TAAU-inspired [V] |
| License | **MIT** [V] | **BSD 3-clause** [V] |
| Languages | HLSL and GLSL, Vulkan backend provided; GLES 3.2 possible [V] | GLSL (Vulkan, GLES) and HLSL [V] |
| Simplifications | shader presets **Quality/Balanced/Performance** (independent of the scale ratio); passes mostly in **fragment shaders**; **explicit FP16** (`VK_KHR_shader_float16_int8`), 16-bit vectors; do not assume a subgroup size (Mali = 16) [V] | **2 passes**: Convert (depth clip, luma history, vectors) then Upscale (Lanczos over 9 YCoCg samples, min/max/variance box, clamp, blend); no pyramid, RCAS not required; luma+YCoCg packed into R32UI; 3 passes (with 3x3 dilation and a translucent alpha mask via an "opaque only" color) as a quality option [V] |
| Measured cost | 2800x1260: Quality 1.5x = 6.5 ms (Immortalis-G715) / 4.1 ms (G720); Performance 2x = 4.6 / 2.5 ms; 2400x1080 Balanced 2x = 2.2 ms (G720) [V] | 630x1400 → 1260x2800 (Snapdragon 8 Gen 3): **2 fragment passes 0.905 ms**, 2 compute passes 1.80 ms, 3 compute passes 2.02 ms [V] |

[E] For Android: start from the SGSR 2 scheme (2 fragment passes); it fits within the 90 fps budget (11 ms), and fragment passes avoid the bad cases of compute on tile-based GPUs. On PC, use the FSR 2.2 scheme (5 passes) or a version merged into 3 passes.

## 4. Known pitfalls and countermeasures

1. **Particles, smoke, sparks, track dust, water spray**: without vectors or depth → trails. Countermeasure [V]: a **reactive** mask = alpha of the blended object, capped at **0.9**; write vectors for transparent objects where possible. Option [V]: a mask generated automatically by comparing opaque-only color and final color (starting thresholds: threshold 0.05, scale 5, max 0.9).
2. **Thin objects** (fences, cables, mirrors, wings seen from afar): FSR 2 locks or a widened box. [E] Check track fences and poles first.
3. **Shimmering of high-contrast textures**: luminance instability + moderate mip bias [V/E].
4. **Headlights, tail lights, lamps, specular highlights**: high luminance → the `c/(1+max)` compression prevents a bright pixel from dominating; [E] tail lights in the rain and glows (additive sprites) must go into the reactive mask or **T&C** (0 = lock intact, 1 = lock removed) [V for the semantics].
5. **Sliding reflections** (bodywork, EMBM, puddles): the vector is that of the surface, not of the reflected object. [E] Mark pixels with a large reflective contribution in the T&C mask (0.3–0.6), or reduce accumulation on the bodywork; do not rely on locks.
6. **Camera change and replay**: `reset` (clear the history) on every cut, teleport, exit from menu/pause, switch to slow motion, resolution change [V for the cut; E for the others].
7. **Split screen** [E]: one history, one previous depth and one jitter counter **per view**; dispatch the upscaler per viewport (rectangle); never read another view's history (clamp sampling to the rectangle).
8. **UI, rev counter, HUD**: composited **after** the upscaler, at full resolution [V]. No jitter on the UI.
9. **Position in the pipeline** [V]: before the upscaler (render resolution, with jitter): SSR, SSAO, denoisers, exposure if any. After (display resolution): **motion blur, depth of field, bloom, tonemapping**, grain, chromatic aberration, vignette. Input in pre-exposed **linear HDR**, HDR flag → reversible internal compression. [E] If our engine stays in LDR (PS2 sRGB output), the upscaler also works in LDR without the HDR flag; in that case, moving the engine to linear HDR is not essential for a first version. The upscaler replaces TAA: do not chain them.
10. **Inputs to watch** [V]: `frameTimeDelta` in ms; reversed/infinite depth declared; all objects (including the sky and UV texture animations) must have correct vectors, otherwise trails appear.

## 5. Recommended minimal in-house plan [E]

```
Pass A (render, fragment):
  dilate 3x3 -> (mv of the closest, closest depth)
  reprojected previous depth (or re-read of the previous depth via mv)
  disocclusion (Ksep formula), color -> YCoCg compressed c/(1+max) ; luma -> 4-frame history
Pass B (display, fragment):
  for each display pixel: render position = (p+0.5)/scale - 0.5 - jitter
  4x4 samples, weight L2sq(dist² * kernelBias) ; 3x3 variance box (k=1..1.25)
  hist = Catmull-Rom(history, uv - mv) ; clip into the box (unless locked)
  wNew = wLanczos ; capped by velocity (see §1) ; reactive/disocclusion -> wNew -> 1
  output = inverse compression ; RGBA16F history
Pass C (optional): RCAS
```
Budget: render at 67 % (2.25x fewer pixels) minus ~1 ms of upscaler. Jitter of 18 phases (1.5x) to 32 phases (2x). Mip bias -1.58 to -2.

## Sources

- AMD FSR 2 README (passes, formats, costs, jitter, bias, placement): https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/master/README.md
- FSR 2, disocclusion: https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/master/src/ffx-fsr2-api/shaders/ffx_fsr2_depth_clip.h
- FSR 2, accumulation: https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/master/src/ffx-fsr2-api/shaders/ffx_fsr2_accumulate.h
- FSR 2, Lanczos sampling: https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/master/src/ffx-fsr2-api/shaders/ffx_fsr2_upsample.h
- FSR 2, constants and tonemap: https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/master/src/ffx-fsr2-api/shaders/ffx_fsr2_common.h
- FSR 3.1 upscaler manual (passes, memory, non-persistent locks): https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-upscaler/
- FSR 2.3 manual: https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-temporal/
- FSR 3.1 reviews: https://www.techpowerup.com/review/amd-fidelity-fx-fsr-3-1/ ; https://www.techspot.com/review/2860-amd-fsr-31-versus-dlss/
- Arm ASR: https://github.com/arm/accuracy-super-resolution ; https://github.com/arm/accuracy-super-resolution-generic-library ; https://vulkan.org/user/pages/09.events/vulkanised-2025/T24-Sergio-Alapont-Arm-ArmASR.pdf
- SGSR 2: https://github.com/SnapdragonStudios/snapdragon-gsr (sgsr/v2) ; https://www.qualcomm.com/developer/blog/2024/10/introducing-snapdragon-game-super-resolution-2
