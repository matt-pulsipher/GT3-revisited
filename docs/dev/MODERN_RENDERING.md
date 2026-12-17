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

## Diagnostics

| Variable | Effect |
|---|---|
| `GT3R_GBUF_MERGED=1`, `GT3R_GBUF_SEPARATE=1` | The G-buffer in the scene's pass, or in its own pass |
| `GT3R_ENV_CUBE_FACES=1` | The reflection cube drawn a face a pass |
| `GT4R_CINEMA=<tiers><flags>` | Gran Turismo 4: tiers `1`..`4` or `all`, and `nobloom`, `notonemap`, `noadapt`, `nogtao`, `nomblur`, `nodof`, `nopbr`, `noshadows`, `nolights`, `novol`, `nossgi`, `noglare`, `nospray`, `rt0`..`rt3` (measuring what a pass costs) |
| `GT4R_RT=off|shadows|standard|full` | Gran Turismo 4: the ray tracing mode |
| `GT3R_TEXTURE_FORMAT=ASTC 4x4|ASTC 6x6|BC7|BC3`, `GT3R_TEXTURE_MIN_SIDE=N`, `GT3R_ASTC_QUALITY=0..100` | Texture compression: only that format, the smallest side compressed, astcenc's effort (testing) |

A first run after a build can differ from later ones while the Full passes' pipelines are still being built in the
background (the race draws the Original picture until they are ready): compare pictures from frame 450 on, or from a
second run.

## Work in progress

Being worked on in separate branches, documented in their own pages as they land: a cheaper and better looking motion
blur ([MOTION_BLUR](MOTION_BLUR.md)), faster ray tracing ([RAY_TRACING](RAY_TRACING.md)), HDR output for HDR displays,
Android included ([HDR](HDR.md)), NVIDIA DLSS, DLAA and frame generation ([DLSS](DLSS.md)), and Vulkan extensions
through a patched SDL: a pipeline cache on disk, fewer descriptor writes, hardware ray queries
([VULKAN_EXTENSIONS](VULKAN_EXTENSIONS.md)).
