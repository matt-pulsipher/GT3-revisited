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
DLSS, [DLSS](DLSS.md)) replaces it. With it off the picture is the same as before, pixel for pixel. At quality the
rebuilt 4K picture is 37 to 40 dB from the native one; signs, the distant road and kerbs come out sharper than native,
car edges the same, small car details (plates, badges) a little softer. Known limits: very thin geometry (antennas)
breaks up slightly, and the edges of a car ahead smear a little in its own spray (no reactive mask for particles yet).
Not tested live: split screen and VR.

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

### Other picture fixes

- One-pixel bright dots in the ray-traced reflections (seams of a car body catching a street lamp) are held to what
  the pixels around them show.
- The course's lamps keep the proportions of their colour: their channels go past 1 (a tunnel's sodium lamp is
  1.6 0.9 0.4) and cutting each at 1 had turned orange into greenish yellow.
- Volumetric spray at 60% of its opacity, so the car ahead stays visible in its own spray.
- Lamp highlights on pale paint roll off instead of burning out.
- Gran Turismo 4: the music loader counts the time from when the stream's voices were keyed, and leaves out the pauses
  exactly; it could fall behind for the rest of a piece.

## Diagnostics

| Variable | Effect |
|---|---|
| `GT3R_GBUF_MERGED=1`, `GT3R_GBUF_SEPARATE=1` | The G-buffer in the scene's pass, or in its own pass |
| `GT3R_ENV_CUBE_FACES=1` | The reflection cube drawn a face a pass |
| `GT4R_CINEMA=<tiers><flags>` | Gran Turismo 4: tiers `1`..`4` or `all`, and `nobloom`, `notonemap`, `noadapt`, `nogtao`, `nomblur`, `nodof`, `nopbr`, `noshadows`, `nolights`, `novol`, `nossgi`, `noglare`, `nospray`, `rt0`..`rt3` (measuring what a pass costs) |
| `GT4R_RT=off|shadows|standard|full` | Gran Turismo 4: the ray tracing mode |
| `GT3R_GPU_TIMING=1`, `GT3R_GPU_TIMING_FRAMES=<n>` | The GPU's time in each pass, logged every n frames (300); see below |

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
