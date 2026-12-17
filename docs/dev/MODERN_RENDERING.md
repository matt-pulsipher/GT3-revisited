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

A first run after a build can differ from later ones while the Full passes' pipelines are still being built in the
background (the race draws the Original picture until they are ready): compare pictures from frame 450 on, or from a
second run.

## Work in progress

Being worked on in separate branches, documented in their own pages as they land: a cheaper and better looking motion
blur ([MOTION_BLUR](MOTION_BLUR.md)), faster ray tracing ([RAY_TRACING](RAY_TRACING.md)), HDR output for HDR displays,
Android included ([HDR](HDR.md)), NVIDIA DLSS, DLAA and frame generation ([DLSS](DLSS.md)), and Vulkan extensions
through a patched SDL: a pipeline cache on disk, fewer descriptor writes, hardware ray queries
([VULKAN_EXTENSIONS](VULKAN_EXTENSIONS.md)).
