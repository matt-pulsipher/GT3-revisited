# Modern rendering

The optional rendering passes (`render/cinema_pass.*`, "Lighting & shading" HDR / Full, ray tracing, volumetric
spray) and the work done on them in December 2026: what they draw, their settings, what each change saved and how it
was checked. [RENDERING](RENDERING.md) describes the renderer as a whole; this page covers the passes on top of it.
The research behind the choices is in [research/](research/README.md).

The passes need Vulkan or Metal (not OpenGL ES). With "Lighting & shading" at Original none of them runs, and the
picture is the game's own.

## Rules the work followed

- Every change to the picture had to be both faster (or the same cost) and better looking, shown side by side with
  the build before it at night, in the rain and by day, and over consecutive frames in motion. When in doubt the
  picture stayed the same.
- A change meant to leave the picture alone was compared pixel by pixel with the build before it (mean difference,
  pixels more than 8 levels apart, largest difference) on Special Stage Route 5 (night), Tsukuba Circuit Wet (rain)
  and Tsukuba Circuit (day), and on Gran Turismo 3's Trial Mountain and Special Stage Route 5 for the shared engine.
- The whole test suite ran with and without the Gran Turismo 4 disc (`GT4R_DISC`).

## Settings

| `config.ini [video]` | Default | Effect |
|---|---|---|
| `lighting_shading` | `original` | `hdr`: HDR, bloom and tone mapping (tier 1). `full`: tiers 1 to 3, lights, materials, car shadows, GTAO, SSGI, motion blur, depth of field |
| `ray_tracing` | `off` | `shadows`, `standard`, `full`, on top of `full` lighting (compute-shader BVH, no hardware ray tracing) |
| `tire_spray` | `original` | `volumetric`: GPU fluid spray, dust and snow (tier 4) |
| `temporal_aa` | `on` | With `full` lighting: each frame drawn a fraction of a pixel aside (Halton 2, 3) and averaged with the frames before it along the motion vectors (`cinema_taa.frag`). Smooths the edges and the lit reflections, which MSAA cannot reach (the lighting reads one sample a pixel) |
| `motion_blur` | `light` | `off`, `light` (0.4 of the full shutter and of the longest blur), `full`. With `full` lighting |
| `upscaler` | `temporal` | `dlss` / `dlaa`: NVIDIA DLSS ([DLSS](DLSS.md)); `fsr`: AMD FSR 3.1; `asr`: Arm ASR (both below), in builds that have them. `asr_preset` = `quality` / `balanced` (default) / `performance`: Arm's shader preset |
| `upscaling` | `off` | With `full` lighting and the temporal anti-aliasing: `quality` (67% each way), `balanced` (58%), `performance` (50%) on top of `render_scale`. The scene and the passes up to the anti-aliasing are drawn at that size; `cinema_taau.frag` rebuilds the picture at its own size from the frames before it, `cinema_rcas.frag` sharpens it, and the passes after it (depth of field, motion blur, bloom, exposure, composite) run at the full size. The model textures are sampled with a negative mip bias (log2 of the share, at most 2 levels); Metal ignores sampler LOD bias, so on macOS and iOS the textures stay at the usual detail |

Gran Turismo 4 also has **Settings → Display → Picture quality**, which sets the rows below it together:

| Picture quality | Lighting | Ray tracing | Spray | MSAA | Anisotropy | Car detail | Draw distance | Showroom wheels |
|---|---|---|---|---|---|---|---|---|
| Original | original | off | original | 4x | 4x | original | original | off |
| High | full | off | volumetric | 4x | 16x | full | original | on |
| Maximum | full | full | volumetric | 4x | 16x | full | unlimited | on |

Maximum keeps 4x MSAA: with the temporal anti-aliasing, 8x looked the same and cost 2.4 ms a frame at 1920 x 1080. Any
other mix reads as Custom. The 3D resolution stays the player's.

## Frame of the Full passes

```
View3D::draw
  scene pass                      the game's picture (RGBA8), depth; on phones and tablets also the G-buffer
  reflection cube                 six faces in one pass, copied into the cube's layers
  CinemaPass::encode
    G-buffer (encode_aux)         normals, velocity + material, albedo, depth (desktop: its own pass)
    half-resolution G-buffer      normals, linear depth, decoded velocity
    light culling                 per 32 x 32 tile, a 64-bit mask of the lights reaching it
    ray tracing (if on)           shadows, reflections, 1-bounce GI + AO, temporal accumulation
    lighting                      linear HDR; lights per tile and per depth slice
    emissive, GTAO, SSGI, spray
    temporal AA or upscaler       at the scene's size, or rebuilt at the picture's size
    depth of field, motion blur, bloom, auto exposure, composite and tone mapping
```

## What changed, and what it saved

Times are milliseconds a frame on an NVIDIA RTX 2000 Ada (70 W), Windows, Vulkan, 6 cars, median of three runs on an
otherwise idle machine, at 3840 x 2160 unless stated (a 1280 x 720 window with `render_scale = 3.0`, `msaa = 1`).

| Course | Before (Dec 16, 14:00 build) | After, native | After, upscaling quality | After, upscaling performance |
|---|---|---|---|---|
| Special Stage Route 5 (night) | 16.8 | 15.3 | 10.2 | 8.4 |
| Tsukuba Circuit (day) | 12.5 | 12.4 | 8.9 | 7.7 |
| Tsukuba Circuit Wet (rain) | 13.7 | 13.5 | 10.2 | 8.9 |

The Original look is unchanged at about 4.8 ms (Route 5) at that size.

### Temporal anti-aliasing (`cinema_taa.frag`)

The projection is offset by a Halton (2, 3) point each frame; the aux pass removes that offset from the velocity, so
the motion vectors describe the motion alone. The history is fetched with a five-tap Catmull-Rom filter at the
position the nearest of the 3 x 3 pixels around moved from (the camera's own motion where nothing was drawn), and
pulled towards the mean of this frame's 3 x 3 neighbourhood in YCoCg until it lies within its deviation box, so
nothing trails. Highlights are compressed with c / (1 + max(c)) while averaging, so a single bright pixel does not
flicker. Cost: about 1.3 ms at 3840 x 2160.

### Temporal upscaling (`cinema_taau.frag`, `cinema_rcas.frag`)

See the `upscaling` row above. The upscaler's input is `CinemaPass::UpscaleInput` (the jittered linear HDR colour, the
depth, the motion vectors, the half-resolution depth, the input and output sizes, the jitter, a reset flag, the
matrices, the exposure and the frame time) and `CinemaPass::encode_upscale` is the one place another upscaler (NVIDIA
DLSS, [DLSS](DLSS.md); AMD FSR 3.1, below) replaces it. With it off the picture is the same as before, pixel for pixel. At quality the
rebuilt 4K picture is 37 to 40 dB from the native one; signs, the distant road and kerbs come out sharper than native,
car edges the same, small car details (plates, badges) a little softer. Known limits: very thin geometry (antennas)
breaks up slightly, and the edges of a car ahead smear a little in its own spray (no reactive mask for particles yet).
Not tested live: split screen and VR.

### AMD FSR 3.1 (`render/fsr.cpp`, `GT3R_FSR` builds)

`[video] upscaler = fsr` runs AMD FidelityFX Super Resolution 3.1 (FSR 3.1.4, the upscaler only: no frame generation)
in the place of `cinema_taau.frag` / `cinema_taa.frag`, from the same input as NVIDIA DLSS ([DLSS](DLSS.md)): the jittered
linear HDR colour, the depth (reversed Z) and the motion of `cinema_dlss_mv.frag`. `upscaling` picks AMD's ratios
(`off`: native AA at the picture's size, `quality` 1/1.5, `balanced` 1/1.7, `performance` 1/2, `ultra_performance`
1/3); the jitter sequence has AMD's length (8 x ratio², up to 72). FSR works out its own exposure, as DLSS does.

- **Building.** `-DGT3R_FSR=ON` (Windows; off by default) fetches AMD's FidelityFX SDK 1.1.4 release (MIT, 450 MB,
  mostly the samples' media; `-DFETCHCONTENT_SOURCE_DIR_FIDELITYFX=<dir>` takes one already unpacked: it needs
  `PrebuiltSignedDLL/amd_fidelityfx_vk.dll`, `ffx-api/include` and `sdk/LICENSE.txt`). Only `fsr.cpp` sees the SDK's
  headers. The build copies `amd_fidelityfx_vk.dll` and `amd_fidelityfx.license.txt` beside the game. SDL is built from
  source with `sdl-gt3r-vulkan-interop.patch`, as for DLSS.
- **How it runs.** The game opens AMD's signed DLL at run time (no import library: MinGW builds work) through the
  SDK's C interface (`ffxCreateContext`, `ffxDispatch`), with SDL's `VkDevice` and `VkPhysicalDevice`; the context is
  made at the first frame for the picture's size and made again when that changes. Each frame FSR records its compute
  passes into SDL's command buffer between two passes, the textures leaving SDL's layouts and coming back through
  SDL's own barriers. FSR's Vulkan backend takes the extensions the GPU *offers* for the ones the device was made with
  and asks for `vkGetBufferMemoryRequirements2KHR` when VK_KHR_dedicated_allocation is offered; SDL's device has the
  function only under its core name, so `fsr.cpp` hands FSR a lookup that falls back to it (without it, a crash at the
  context's creation). For the same reason FSR picks its 16-bit shaders on GPUs that support `shaderFloat16`, which
  SDL's device does not turn on; NVIDIA's driver runs them (not checked on AMD or Intel).
- **Without it.** Another build, another renderer or the DLL missing: the Upscaler row does not offer AMD FSR (a
  choice made before stays shown, and the game's own upscaler runs).
- **Diagnostics.** `GT3R_FSR_TIMING=1`: FSR's GPU time (Vulkan timestamps), its mean logged every 240 frames.
  `GT3R_FSR_SHARPNESS=<0..1>`: FSR's own sharpening (RCAS) after it (off otherwise). `GT3R_FSR_DEBUG=1`: the SDK's
  parameter checks, in the log.

Measured on the RTX 2000 Ada (70 W), Vulkan, 6 cars, Full without ray tracing, in a race at speed (frame 500 of
`drive=auto, skip=900`), a window of the picture's size (`GT4R_WINDOW`), median frame interval, ms; in brackets the
upscaler's own GPU time:

| | Native (TAA) | temporal Q | FSR Q | DLSS Q | temporal P | FSR P | DLSS P |
|---|---|---|---|---|---|---|---|
| Route 5, 3840 x 2160 | 15.3 | 10.0 | 12.8 (5.0) | 15.0 (6.4) | 7.8 | 10.0 (3.7) | 16.0 (9.3) |
| Tsukuba, 3840 x 2160 | 11.1 | 8.1 | 11.0 (5.1) | 13.4 (6.4) | 6.8 | 8.7 (3.5) | 14.8 (9.3) |
| Route 5, 1920 x 1080 | 3.9 | 2.8 | 3.5 (1.2) | 4.2 (1.8) | 2.6 | 3.1 (1.0) | 4.3 (2.4) |
| Tsukuba, 1920 x 1080 | 3.0 | 2.8 | 3.1 (1.2) | 3.7 (1.8) | 2.6 | 2.9 (0.9) | 4.0 (2.6) |

The picture, against the native one and frame to frame (the 4K figures; 1080p the same way):

- **Still** (the car held on the grid): FSR is the steadiest of all (pixels changing by more than 8 levels between two
  frames: 0.7 % at Tsukuba, against 1.6 % for the game's upscaler at quality and 3.2 % natively) but the softest: small
  writing on boards blurs (mean luma gradient 4.1 against 5.5 native and 5.8 for the game's upscaler, which sharpens
  with RCAS). `GT3R_FSR_SHARPNESS=0.5` gets some of it back (4.5) at no visible cost in steadiness.
- **In motion**: FSR's picture is the closest to the native one (PSNR 39.8 dB at Route 5 quality, the game's 37.4,
  DLSS's 37.8) and its edges stay smooth at performance, where the game's upscaler leaves stair steps on the car's
  roof and the cars ahead; it is softer on boards there too.
- **Cost**: FSR's passes take 3.5 to 5 ms at 4K on this GPU, against about 1 ms for the game's upscaler, so FSR at a
  given ratio is 2 to 3 ms slower; FSR performance costs what the game's quality does at Route 5 (10.0 ms).

So AMD FSR is not faster than the game's upscaler at any setting here, and only trades sharpness for steadiness at
an equal cost; it stays an option for players who prefer that look (and, on Radeon and Arc cards, the only vendor
upscaler on offer), off by default and out of default builds. Not tested: AMD and Intel GPUs, split screen, VR,
the photo mode's fixed-size renders (they keep the game's own path).

**Android.** FSR 3.1 has no Android release; the DLL is Windows-only. Its Vulkan backend (`sdk/src/backends/vk`) and
the upscaler (`sdk/src/components/fsr3upscaler`) are MIT sources that could be built with the NDK behind the same
`fsr.h` (Android's SDL already carries the interop patch): about 50 MSVC-only calls to replace (`wcscpy_s`,
`_countof`, `windows.h`), and the shader permutations generated by AMD's `FidelityFX_SC.exe` (Windows) at build time.
FSR's GPU cost scales with the picture's pixels: 1.0 to 1.2 ms at 1080p on a 70 W desktop GPU is several times that on
an Adreno, against one fragment pass for the game's upscaler, so it was not ported. Arm's Accuracy Super Resolution (MIT, derived from FSR 2, tuned for mobile GPUs) was tried
there instead (below).

License: AMD FidelityFX SDK, Copyright (c) 2024 Advanced Micro Devices, Inc., MIT; its text ships beside the game as
`amd_fidelityfx.license.txt`.

### Arm ASR (`render/asr.cpp`, `GT3R_ASR` builds)

`[video] upscaler = asr` runs Arm Accuracy Super Resolution (Arm's generic library 25.06: AMD's FSR 2.2.2 reworked by
Arm for mobile GPUs, most passes as fragment passes, 16-bit arithmetic) in the same place and from the same input as
FSR 3.1 above. `upscaling` picks the ratio (`off`: native AA, 1/1.5, 1/1.7, 1/2, 1/3); `asr_preset` picks Arm's shader
preset, independent of the ratio: `quality` is FSR 2's work, `balanced` (the default) and `performance` leave parts of
it out (cheaper storage formats, no luma instability term, ...).

- **Building.** `-DGT3R_ASR=ON` (off by default; any platform with Vulkan: Windows, Linux, Android) fetches Arm's
  repository at 25.06 (`-DFETCHCONTENT_SOURCE_DIR_ARM_ASR=<dir>` takes a checkout already there) and compiles its core
  and Vulkan backend into the static library `gt3r_arm_asr`; nothing ships beside the game. Its shaders come as SPIR-V
  that Arm generates from its HLSL with its own `FidelityFX_SC.exe` (Windows only) and keeps in the repository, with
  their reflection; they are used as they are, as the engine's own shaders are (compiled offline, committed), so no
  shader compiler is needed on any build machine. SDL is built from source with `sdl-gt3r-vulkan-interop.patch`; the
  APK (`android/` of the game, `-Pasr[=<dir>]`) needs an `SDL_DIR` that carries the patch.
- **How it runs.** The device is made with `shaderFloat16` and `shaderInt16` asked for (Arm's prebuilt shaders use
  16-bit types), added to DLSS's or the ray queries' Vulkan options when those are set, and taken out again if the
  device cannot be made with them (ASR then off). The backend calls five instance functions and two commands by name
  while the game links no Vulkan loader: `render/asr_vk_loader.h`, included first, turns them into pointers filled from
  SDL's `vkGetInstanceProcAddr`. Each frame ASR records its passes into SDL's command buffer; its last pass draws into
  the shared output target (no compute storage needed), and the depth goes to `DEPTH_STENCIL_READ_ONLY_OPTIMAL`
  around it, as Arm's backend has it. Fixes to how Arm's code is used:
  - the context is made for the scene's **exact** size and made again when the mode changes: made for a larger
    maximum (FSR's way, `ENABLE_DYNAMIC_RESOLUTION`), Arm's passes read their scene-sized targets as if they were that
    size, and the picture came out dotted and dimmer at night (Route 5: 27 dB from the native picture instead of 35.5)
    and misplaced with the quality preset;
  - `cmake/patches/arm-asr-unified-memory.patch` (applied at configure time, to a given tree too): Arm's backend skips
    device-local memory that is also host-visible except on Android, so under Linux on a phone or tablet GPU (Turnip on
    the Adreno 840) it found none and made no context;
  - `FFXM_FSR` defined and `<cwchar>` included first for Arm's sources (its blob accessors, Linux's libstdc++).
  - `cmake/patches/arm-asr-sync.patch`: Arm's barriers did not cover what its passes do (render targets written as
    colour attachments but synchronised as shader writes, fragment-shader reads synchronised at the compute stage, no
    barrier between two passes writing the same storage image or target, `VK_DEPENDENCY_BY_REGION_BIT` while its passes
    read their neighbours' pixels). Desktop drivers and Turnip forgive it; Qualcomm's driver on the Pad 4 showed passing
    colour faults;
  - no `ENABLE_AUTO_EXPOSURE` (an exposure of 1, the game's own applied after): on Qualcomm's driver, Arm's auto
    exposure, worked out in 16 bits, went wild when the light changed (under the Dunlop arch at Tsukuba: about 3 s of a
    black, then saturated picture, the game's exposure reading ASR's output and adapting back).
- **Diagnostics.** `GT3R_GPU_TIMING=1` (render/gpu_timing.h) times it as `asr` (with the motion pass it shares with
  DLSS and FSR), the game's upscaler as `upscaling` + `sharpening`. `GT3R_ASR_SHARPNESS=<0..1>`: Arm's RCAS after it.
  `GT3R_ASR_DEBUG=1`: Arm's parameter checks in the log.

Measured on the RTX 2000 Ada (70 W), as FSR above (frame 500, 6 cars, Full without ray tracing), median frame
interval, ms; in brackets the upscaler's GPU time (temporal: its two passes; ASR at the balanced preset unless named):

| | temporal Q | ASR Q | FSR Q | temporal P | ASR P | ASR P, perf. preset | FSR P |
|---|---|---|---|---|---|---|---|
| Route 5, 3840 x 2160 | 9.5 (1.8) | 10.8 (3.1) | 12.5 (4.7) | 7.6 (1.8) | 8.0 (2.4) | 7.8 (2.2) | 9.5 (3.8) |
| Tsukuba, 3840 x 2160 | 7.8 (1.8) | 8.5 (2.8) | 10.5 (4.6) | 6.4 (1.7) | 6.5 (2.1) | 6.6 (2.1) | 8.4 (3.9) |
| Route 5, 1920 x 1080 | 2.7 (0.45) | 3.0 (0.75) | 3.3 (1.1) | 2.6 (0.42) | 2.6 (0.56) | 2.5 (0.52) | 2.7 (0.91) |
| Tsukuba, 1920 x 1080 | 2.4 (0.41) | 2.5 (0.69) | 2.8 (1.1) | 2.4 (0.42) | 2.5 (0.53) | 2.5 (0.52) | 2.6 (0.90) |

(ASR's quality preset: 3.5 to 3.6 ms at 4K quality, near FSR 3.1.) The picture (PSNR from the native picture,
frame-to-frame change of a still picture: pixels changing by more than 8 levels):

- **In motion** ASR lies between the two: at 4K Route 5 quality 39.0 dB (temporal 37.4, FSR 39.8), performance 38.6
  (temporal 36.4, FSR 38.8); at Tsukuba about the game's (36.6 / 35.7 against 37.1 / 35.7). Its edges at performance
  stay smooth where the game's upscaler leaves stair steps on the car (as FSR's); the performance preset loses most of
  that (36.0 dB at Route 5).
- **Still** it is steadier than the game's upscaler (Tsukuba 4K quality 1.4 % against 1.6 %, performance 1.1-1.3 %
  against 2.1 %; FSR 0.7 %) and softer (mean luma gradient 2.3 against 2.8, FSR 2.1): small writing loses some
  sharpness, less than with FSR.

So on a desktop GPU ASR is FSR 3.1's look for less (1.5 to 2.5 ms less at 4K) but still costs more than the game's
upscaler at the same ratio (0.3 to 1.3 ms at 4K, 0.1 to 0.3 ms at 1080p), for steadier still pictures and smoother
edges in motion, at some loss of sharpness.

**Tablet** (OnePlus Pad 4, Adreno 840, Turnip under Linux, 2412 x 1080 as on the OnePlus 10T, Full, frame 1500 of
`drive=auto, skip=900`): the upscaler's GPU time (`GT3R_GPU_TIMING=1`, mean of 300 frames), ms, and in brackets that
time at 1 GHz (the GPU's clock moved between 750 and 1070 MHz from run to run with its temperature, 44 to 57 °C):

| | temporal Q | ASR Q | temporal P | ASR P | ASR P, perf. preset |
|---|---|---|---|---|---|
| Route 5 | 1.70 (1.60) | 2.74 (2.62) | 1.52 (1.43) | 1.90 (2.03) | 1.79 (1.55) |
| Tsukuba | 1.46 (1.50) | 2.97 (2.69) | 1.53 (1.18) | 2.55 (1.93) | 2.31 (1.74) |

On the tablet too, ASR is never cheaper than the game's upscaler: at performance it costs 0.1 to 0.8 ms more a frame
(the performance preset 0.1 to 0.6), at quality about 1 to 1.2 ms more, for the same gains as on the desktop (steadier
when still, smoother edges at performance; the night picture at Route 5 shows the car's edges without the game's stair
steps). It works on the Adreno 840 under Turnip (with the memory fix above); the APK (`-Pasr`) was built but not run
here. ASR stays an option, off by default and out of default builds; the game's upscaler stays the default everywhere.

License: Arm Accuracy Super Resolution, Copyright (c) 2023 Advanced Micro Devices, Inc., Copyright (c) 2024-2025 Arm
Limited, MIT (the engine's and the game's `THIRD-PARTY-NOTICES.md`).

### Lights per depth slice (`cinema_lighting.frag`)

The light culling gives each 32 x 32 tile the lights that reach it; a tile that spans the road near the camera and the
scenery far away held both. The CPU now also fills a 64-bit mask for each of 64 slices of depth, 4 m deep (the last
one everything beyond), with the lights whose sphere reaches that slice, and a pixel looks only at the lights in both
its tile's mask and its own slice's. The lights skipped did not reach the pixel, so the picture is the same (at most
one pixel one level apart). With ray tracing off a build of the lighting shader without the ray-traced paths runs
(1,777 SPIR-V instructions against 2,891), and the lights' directions are normalised once a frame on the CPU. The
lighting pass at 3840 x 2160: Route 5 about 5.9 to 3.0 ms, Paris (night) 5.75 to 3.3 ms. Tried and dropped, slower:
16-pixel tiles cut into slices (the culling went from 0.1 to 1 to 2 ms), one light loop per kind of surface.

### G-buffer in the scene's own pass (`gbuffer.glsl`, `gbuffer_out.glsl`, `PipelineKey::gbuf`)

The Full passes need the scene's normals, velocity, material and albedo. They were drawn in a second pass over every
model (`encode_aux`). The scene's pass can now write them to three more targets itself, the scene's depth kept and
read in place of the aux depth; car glass is written at the end of the same pass. Used on phones and tablets only
(`platform::is_mobile`): on a desktop GPU every overdrawn pixel of the game's many passes writes four targets to
memory, and on the RTX 2000 Ada the merged pass took 0.9 to 1.0 ms more than the separate one (Route 5 16.2 against
15.3 ms, Tsukuba 13.5 against 12.5). Tile GPUs keep the targets in tile memory and save a whole geometry pass; this is
to be measured on the device. `GT3R_GBUF_MERGED=1` and `GT3R_GBUF_SEPARATE=1` force either way. Not used with MSAA, the
depth of field or the screen passes after the scene. Sky and backdrop write neutral values, so tile GPUs keep their
early depth rejection. The four targets are 160 bits a pixel, above the 128 Arm advises; the formats sit in one place
to move the velocity to RG16F later.

### Reflection cube in one pass (`View3D::render_env_cube`)

The six faces of the cars' reflection map are drawn into one 2D texture (3 x 2 faces, each in its own viewport) in one
render pass, then copied into the cube's layers in one copy pass. The shaders still read a cube, so its filtering stays
seamless. One render pass instead of six matters on tile GPUs, and the cube is never a render target: drawing into a
cube's layer made the reflections flicker on an Adreno 650 (Galaxy Tab S7), which the engine already worked around by
going through a 2D target (#590). No mips, clears rather than loads, the depth not stored. `GT3R_ENV_CUBE_FACES=1` goes
back to a pass per face, as does a 2D target that cannot be created. The cube's contents: one texel in 98,304 one level
apart (rounding of the offset viewports); Gran Turismo 3's 5-bit cube identical.

### Uploads (`render::KeptStaging`, `GpuContext::gather_uploads`)

The animated textures of a course (signs and lights recoloured by CLUT animations) made and freed a transfer buffer
each frame; they now keep one, and a frame's small uploads (animated textures, moving models) go in one command buffer
submitted before the next draws. The main thread's work on Route 5 went from 2.42 to 1.83 ms a frame with the same
picture.

### Ray tracing

Lamp rays are shared by each 2 x 2 of pixels at night with the temporal anti-aliasing (one pixel of four traces them,
another each frame, for those on the same surface), one ray serves a car's two headlamps past 6 m, lamps out of reach
are skipped, and the 1-bounce GI traces one ray a pixel. Route 5 at night with ray tracing full, 1920 x 1080: 14.4 to
11.6 ms. Further work: [RAY_TRACING](RAY_TRACING.md).

### Texture compression on phones and tablets (`render/block_compress.*`, `render/block_cache.*`)

`[video] texture_compression` (off by default) was already there: the engine encoded large opaque textures (512 x 512 and
up) in BC7, ASTC 4x4 or BC3, the first the GPU offers and draws right (`GpuContext::check_block_format`). On a phone it
did nothing for Gran Turismo 4: no texture of a race reaches 512 x 512, and an Adreno GPU offers BC7 before ASTC. Now:

- ASTC 4x4 comes first when the GPU offers it (phones, tablets, Apple), from 64 x 64 up; BC7 and BC3 keep 512 x 512.
  Opaque mipmapped textures only, as before: astcenc kept the exact alpha 0 and 255 of only 32 of the 95 textures with
  alpha, which cut-outs and reflectivity are compared with.
- ASTC is encoded by Arm's ASTC Encoder 5.3.0 (`third_party/astcenc`, Apache 2.0) at effort 10 ("fast") instead of the
  engine's single-partition encoder.
- The encoded mip chains are kept on disk (`<user data>/texture_cache/`, 256 MB at most, the oldest removed first),
  keyed by the texels' hash, size, format and the encoder's version and effort. The log ends with
  `Texture compression: N textures encoded in X ms ..., M read from the cache in Y ms`.
- `BlockFormat::ASTC_6x6` (3.56 bits a texel) exists for `GT3R_TEXTURE_FORMAT="ASTC 6x6"` only: it is visibly softer.

Quality, on the 277 mipmapped textures of a Tsukuba race (6 cars) from 64 x 64 up, level 0, RGB PSNR of the decoded
blocks against the texels:

| Encoder | Opaque | With alpha (not compressed in the game) | Speed on the OnePlus Pad 4's CPU |
|---|---|---|---|
| The engine's ASTC 4x4 (before) | 43.95 dB | 31.6 to 34.4 dB | 40 Mtexels/s |
| The engine's BC7 (mode 6) | 44.60 dB | | |
| astcenc ASTC 4x4, effort 10 (now) | 48.87 dB | 45.2 to 45.6 dB | 4.5 Mtexels/s |
| astcenc ASTC 4x4, effort 30 / 60 | 49.62 / 50.17 dB | | 2.6 / 1.4 Mtexels/s |
| astcenc ASTC 6x6, effort 10 / 60 | 40.39 / 41.68 dB | | 4.0 Mtexels/s (effort 10) |

On the OnePlus Pad 4 (Adreno 840, Mesa Turnip, Vulkan), 6 cars, chase view, frame 1500 of a scripted race:

| | Tsukuba | Deep Forest | New York | Nürburgring |
|---|---|---|---|---|
| Textures compressed | 184 | 80 | 41 | 45 |
| Model texture memory saved | 10.1 of 50.8 MB (20%) | 6.3 of 53.8 MB (12%) | 1.2 of 35.7 MB (3%) | 6.6 of 47.8 MB (14%) |
| First load: encoding | 0.66 to 1.18 s | 0.55 s | 0.10 s | 0.32 s |
| Later loads: from the cache | 4 to 7 ms | 3 ms | 1 ms | 16 to 21 ms |
| GPU ms a frame, off / on (2560 x 1600) | 8.52 / 8.39 | 8.28 / 8.34 | 8.81 / 8.86 | 8.39 / 8.49 |

Every start also encodes the GPU check's 512 x 512 picture (13 to 22 ms on the Pad 4, not kept in the cache).
GPU time is the sum of the frame's command buffers measured by the driver's own timestamps (`MESA_GPU_TRACES=print`,
median of the last 600 frames, mean of three interleaved runs each). The differences are within the runs' spread
(about 0.1 to 0.5 ms, the GPU clock chosen by the driver from 461 to 726 MHz): at these texture sizes the GPU's caches
and its lossless framebuffer compression already keep the texture reads cheap, and the frame's cost is elsewhere. The
GPU temperature after a run was the same with and without (49 to 50 °C).

The picture: with compression off it is the same pixel for pixel as before (and with the engine's ASTC 4x4 forced,
which compressed nothing here); with it on, Tsukuba's frame 1500 is 51.7 dB from the uncompressed one, at most 17
levels apart, 331 of 2 073 600 pixels more than 8 levels apart (the grass by the track), and the same whether its
blocks were encoded or read from the cache. A desktop GPU without ASTC (RTX) still takes BC7 from 512 x 512 up, and a
Gran Turismo 4 race is the same pixel for pixel with it on or off.

Kept off by default: it saves memory and loading time stays short after the first race on a course, but it did not
make the frames measurably cheaper or the tablet cooler, and the picture is near but not exactly the original.

**Texture packs.** A PCSX2 pack's pictures (`scene::Texture::pack`, set where they replace a texture) come with their
alpha resampled and widened from the GS's 0x80, so a picture of an opaque texture reads 250 to 255, and the opaque
rule had left nearly all of them in RGBA8 (GT4 Retexture Mod 3.0.4: 4 of Tsukuba's 499 pictures opaque, 335 at 240
and up everywhere, 157 with real alpha; of a sample of 470 car pictures 70% with graded alpha, their reflectivity, and
9% cut-outs). `render::block_encodable` now lets a pack's pictures go to ASTC with their alpha, except cut-outs of 0
and 255 only, whose mip levels keep their coverage; BC formats and the disc's own textures keep the opaque rule.
astcenc kept the pack's alpha at 49.2 dB on Tsukuba's pictures (0.015% of the texels more than 16 levels off, none
more than 32) and 50.0 dB on the cars' (0.028%, 0.0017% more than 32), their colours at 48.4 and 49.1 dB.

With the Retexture Mod and the HD HUD & UI pack, Tsukuba at 2560 x 1600 on the Pad 4 (6 cars, two clean runs each):

| | Off | On |
|---|---|---|
| Model textures | 177.2 MB | 54.7 MB (592 compressed) |
| GPU ms a frame (the scene's pass) | 8.49, 8.55 (7.31, 7.35) | 8.47, 8.56 (7.29, 7.37) |
| A race's start, first run / later | 32.3 s / 29.6 s | 37.3 s (593 textures encoded in 8.5 s, on the loading threads) / 31.6 s (756 read from the cache in 0.2 s) |

The scene's pass, 4x MSAA in GMEM tiles with its 567 draws replayed for each tile, costs the same with a third of the
texture memory: the reads were not what it waited on. Frame 1500 is 48.3 dB from the uncompressed one; 194 of
4 096 000 pixels differ by more than 48 levels, single pixels of sky through cut-out foliage whose alpha lies at the
alpha test's threshold (the foliage already shows such specks without compression). The HD HUD & UI pack's
pictures are drawn by the 2D renderer and stay RGBA8.

### Other picture fixes

- One-pixel bright dots in the ray-traced reflections (seams of a car body catching a street lamp) are held to what
  the pixels around them show.
- The course's lamps keep the proportions of their colour: their channels go past 1 (a tunnel's sodium lamp is
  1.6 0.9 0.4) and cutting each at 1 had turned orange into greenish yellow.
- Volumetric spray at 60% of its opacity, so the car ahead stays visible in its own spray.
- Lamp highlights on pale paint roll off instead of burning out.
- Gran Turismo 4: the music loader counts the time from when the stream's voices were keyed, and leaves out the pauses
  exactly; it could fall behind for the rest of a piece.

## Thermal governor (phones and tablets)

A phone holds its first minutes' frame rate only until it warms up. On a OnePlus 10T (Adreno 730, 120 Hz screen) with
Full lighting and `upscaling = performance`: 74 fps cold, the GPU at 94 C after 80 s, then Android's own limits took it
to 60, 50 and from 14 minutes on 46 fps (thermal status 3, severe), the back of the phone at 52-53 C. The thermal
governor (`render/thermal_governor.h`, pure; `platform/thermal.h` reads the system; Gran Turismo 4's app applies it,
`app_thermal.cpp`) keeps a rate the device can hold warm, and lowers the cost ahead of the system's throttling.

**Readings.** libandroid's thermal calls, looked up at run time (`AThermal_*`; the app runs from Android 7): the thermal
status (Android 11+, also listened to: every change is logged as it comes), the forecast headroom 10 s ahead (Android 12+;
1.0 is where the system throttles hard; asked every 2 s, Android answers NaN to more than one call a second) and the
headroom of each status (Android 15+: when the system says moderate before 0.83, warm comes 0.03 before it). Neither
on Android 10 and older nor on computers.

**Steps.** A ladder, the costliest first: each refresh rate of the display (`GT3Activity.refreshRates`, the display modes at
its size) and each whole fraction of one, 55 Hz and over, each on the display refresh of its own rate where there is one
(the 10T: 120 on 120 Hz, 90 on 90 Hz, 60 on 60 Hz); then the lowest with the dynamic resolution's top lowered to 85%,
72% and 60% of it (`DynamicScale::set_limit`; not under its 50%, no step under 4%; none without dynamic resolution).
`limit_60fps` (or Android's battery game mode) leaves the rates over 60 out. A step sets SDL's main loop rate whenever it
is under the display's fastest refresh, and asks the window for the display mode of its rate
(`GT3Activity.preferRefreshRate`: vsync then paces the frames evenly, and the panel itself uses less power); SDL learns
of a new refresh only with a new surface, so the loop's rate holds the frames either way.

**Moves.** Every 2 s, by the forecast and the status: warm (forecast 0.80 or more, or moderate) one step down, then 20 s
before another, and none while the forecast falls since the last; hot (0.95, or severe) two steps down, 4 s apart; cool
(under 0.65, light at most) one step up after a minute of it, a minute after the last change. A step up followed within
90 s by warm or hot was one too many: the next waits twice as long (up to 8 minutes; halved again after 5 calm minutes).
And by the frame rate, over 3 s of a race's frames (not the menus', not across a load): under 92% of the step's rate, the
highest rate kept at once, the rates over it not tried for 2 minutes (doubled each time, up to 10). At the lowest rate,
two windows in a row under 95% of it (the dynamic resolution holds frames up to 10% over its target: 55 fps under 60 for
minutes on a warm 10T) take the next resolution limit, that step not tried again for 2 minutes. The step reached is kept
in `<user data>/thermal_state.txt` and taken back by a run started within 15 minutes. The step's rate is also voted on
the window's surface (`ANativeWindow_setFrameRate`, fixed source, always): the 10T on Android 15 kept 120 Hz with the
window's preferred display mode alone. The gap between cool
and warm, the holds and the doubling waits keep it from pumping. Without readings (a computer with `thermal = on`) only
the frame rate moves it, with a try up every minute or more.

**Dynamic resolution and upscaling.** The limit only caps the dynamic resolution's scale; the temporal upscaler
(`upscaling`) still draws the scene at its share of that scale. A change of scale changes the Full passes' size:
`CinemaPass::ensure_targets` releases and creates its targets again, and the temporal history starts over (a few frames
of a less steady picture). Hence few, large steps here (15% of the top each) and long holds; sizing the Full passes'
targets once for the top, as `View3D` does its own, would make the steps free.

**ADPF.** The game thread's performance hint (`APerformanceHint`, Android 13+) needs a power HAL with hint sessions; the
log says why none was given ("the power HAL has no hint sessions": a preferred update rate of -1, the vendor's choice;
the OnePlus 10T gives none). The game declares Android's game modes as its own (`android/app/src/main/res/xml/game_mode_config.xml`: no
downscaled surface, no frame rate override fighting the governor) and reads the one chosen (battery: 60 at the most).

**Log.** `Thermal governor: on; ...; steps: ...` at the start; `Thermal: <step> -> <step> (<why>; headroom, status, fps,
3D scale)` at each change (why: `slow`, `warm`, `hot`, `cool`, `try`); `Thermal: headroom ..., status ..., <heat>; <step>,
<fps>, 3D at ..., display at ... Hz` every 30 s; `Thermal: the race's statistics: <seconds>, <frames>, <average fps>, <late
frames>; <each step>: <seconds> (<share>); <changes>; headroom <least> to <most>; status up to <n>` as each race's view
goes. Settings: `[video] thermal = auto | on | off` (auto: on phones and tablets), `thermal_display = off` (the display's
refresh left at its fastest), `thermal_warm`, `thermal_hot`, `thermal_cool` (the thresholds, for measurements).
`GT4R_THERMAL=1` lets a scripted run use it.

## Diagnostics

| Variable | Effect |
|---|---|
| `GT3R_GBUF_MERGED=1`, `GT3R_GBUF_SEPARATE=1` | The G-buffer in the scene's pass, or in its own pass |
| `GT3R_ENV_CUBE_FACES=1` | The reflection cube drawn a face a pass |
| `GT4R_CINEMA=<tiers><flags>` | Gran Turismo 4: tiers `1`..`4` or `all`, and `nobloom`, `notonemap`, `noadapt`, `nogtao`, `nomblur`, `nodof`, `nopbr`, `noshadows`, `nolights`, `novol`, `nossgi`, `noglare`, `nospray`, `rt0`..`rt3` (measuring what a pass costs) |
| `GT4R_RT=off|shadows|standard|full` | Gran Turismo 4: the ray tracing mode |
| `GT3R_GPU_TIMING=1`, `GT3R_GPU_TIMING_FRAMES=<n>` | The GPU's time in each pass, logged every n frames (300); see below |
| `GT3R_TEXTURE_FORMAT=ASTC 4x4|ASTC 6x6|BC7|BC3`, `GT3R_TEXTURE_MIN_SIDE=N`, `GT3R_ASTC_QUALITY=0..100` | Texture compression: only that format, the smallest side compressed, astcenc's effort (testing) |

A first run after a build can differ from later ones while the Full passes' pipelines are still being built in the
background (the race draws the Original picture until they are ready): compare pictures from frame 450 on, or from a
second run.

## The Full passes on a tile GPU (Adreno)

### Measuring: `GT3R_GPU_TIMING=1` (`render/gpu_timing.h`)

Vulkan timestamps are written between the scene's and CinemaPass's passes and read a few frames later; every
`GT3R_GPU_TIMING_FRAMES` frames (300) the log has a line `GPU timing (ms, mean of N frames): before scene 0.01, scene
2.30, ...; marked 12.40, frame to frame 12.41`. A label's time is the GPU's from the mark before it to its own (several
marks of one label in a frame add up), so "before env cube" is what lies between the end of one view and the next
frame's reflection cube: the 2D renderer, the HUD, the presentation and any time the GPU waits for work. It is built
where SDL is built from source with `sdl-gt3r-vulkan-interop.patch`: `GT3R_VULKAN_EXT` and `GT3R_DLSS` builds, and the
Android builds (on a phone or tablet, `args.txt` in the data folder with the two lines `--env` and `GT3R_GPU_TIMING=1`).
Elsewhere, and with the variable unset, the calls return at once and nothing changes in the picture (checked pixel for
pixel on the PC, Original and Full, Tsukuba and Special Stage Route 5).

On a tile GPU a timestamp after a render pass waits for its tiles to be written out, so a pass's time includes its
binning and its stores. The GPU's clock follows its load: in the measurements below the frames were paced by the CPU
and the presentation (the GPU busy 55 to 65% at 500 to 700 MHz of 1200), so passes are compared within one run, or
as a share of passes a change does not touch, never in milliseconds between runs.

### Profile (December 17)

OnePlus Pad 4 (Adreno 840, Mesa Turnip, Arch Linux chroot), a 2412 x 1080 window like the OnePlus 10T's, 3D at 83%
(2002 x 896, the phones' automatic scale), MSAA 2x (the phones' default), 6 cars, chase view, frames 1200 to 1500,
milliseconds at the clock of that run:

| Pass | Tsukuba, upscaling performance | Route 5 (night), upscaling performance | Tsukuba, native |
|---|---|---|---|
| Scene (the game's own picture, MSAA) | 2.30 | 1.80 | 2.71 |
| G-buffer pass (encode_aux) | 0.29 | 0.37 | 0.88 |
| Half-size G-buffer | 0.10 | 0.13 | 0.33 |
| Car shadow maps and shadows | 0.24 | - | 0.49 |
| Light culling, lighting, emissive | 0.26 | 0.75 | 0.77 |
| Ambient occlusion | 0.19 | 0.22 | 0.64 |
| SSGI | 0.23 | 0.30 | 0.68 |
| Upscaler (cinema_taau) / temporal AA | 1.50 | 1.53 | 1.14 |
| Sharpening (cinema_rcas) | 0.36 | 0.41 | - |
| Motion blur (tiles, gather, composite) | 0.70 | 0.92 | 0.77 |
| Bloom (down, up) | 0.48 | 0.52 | 0.39 |
| Auto exposure | 0.08 | 0.08 | 0.06 |
| Composite and tone mapping | 1.00 | 0.96 | 0.80 |
| Reflection cube | 0.12 | 0.16 | 0.10 |

With upscaling the passes at the picture's size (upscaler, sharpening, motion blur, bloom, composite) are about 4 ms of
the Full passes' 5.6 after the scene; the scene drawn at half size each way still takes about three quarters of the GPU
cycles of the Original look's full-size scene (its geometry, not its pixels).

### Tried on the Adreno 840 and dropped

Each against the build before it in the same conditions, pictures compared pixel for pixel:

- The upscaler writing its picture once (the history, which the sharpening then reads) instead of twice: 32 bits a pixel
  less to memory at the picture's size, the same time (the pass is bound by its arithmetic and its 28 fetches a pixel,
  not by memory), and the sharpening reads the picture before its R11G11B10 rounding, which changed pixels by up to 7
  levels. Not kept.
- The upscaler's nine depths in four gathers: 4% slower.
- Half precision (`mediump`, SPIR-V RelaxedPrecision) on the bloom's and the motion blur's colour arithmetic: Turnip
  gave the same picture bit for bit and the same time, so it does not narrow them; Qualcomm's own driver (the phones'
  APKs) may. Not kept: unmeasurable here, and it would change the phones' picture unseen.
- The composite's PQ encoding with one logarithm instead of two: within the noise (1.5% of the composite).

### Multisampling and the G-buffer in the scene's pass

The G-buffer in the scene's own pass (above) needs a single-sample scene, so with the phones' default MSAA 2x it never
runs and the scene is drawn twice. With `msaa = 1` on Tsukuba (upscaling performance) the scene and the G-buffer took
26% of the other Full passes' time against 33% with MSAA 2x, about 6% of the GPU's frame; the pictures (frame 1500, a
car at speed) differ only along a few edges (mean 0.74 of 255) and look the same side by side, the upscaler's own
anti-aliasing doing what the samples did. Not changed by default: the setting is global, and the menus' cars, which have
no temporal anti-aliasing, would lose their multisampling with it.

### Measuring on the tablet

A first run in a new data folder builds its pipelines while the race draws, so its pictures differ: compare the second
run of the same build in the same data folder. In the chroot an occasional `--shot` picture comes out scrambled (the
read-back, not the frame); run it again.

## Work in progress

Being worked on in separate branches, documented in their own pages as they land: a cheaper and better looking motion
blur ([MOTION_BLUR](MOTION_BLUR.md)), faster ray tracing ([RAY_TRACING](RAY_TRACING.md)), HDR output for HDR displays,
Android included ([HDR](HDR.md)), NVIDIA DLSS, DLAA and frame generation ([DLSS](DLSS.md)), and Vulkan extensions
through a patched SDL: a pipeline cache on disk, fewer descriptor writes, hardware ray queries
([VULKAN_EXTENSIONS](VULKAN_EXTENSIONS.md)).
