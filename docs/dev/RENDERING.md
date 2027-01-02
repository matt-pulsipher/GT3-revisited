# Rendering

The 3D renderer lives in `src/render/` and is built on **SDL_GPU**: Metal on
macOS/iOS, Vulkan on Linux, Android and Windows. PCs whose GPU has no Vulkan
get it through our own implementation of the SDL_GPU calls we use on OpenGL ES
3.0 ([OpenGL ES](#opengl-es)). The 2D UI (`Ui`, `SDL_Renderer`) keeps working
unchanged on top of it.

## Checking the GPU without a disc

`GT3R_TEST_GPU=1 build/gt3r_tests render_gpu_cinema_spray` draws a procedural model with
Full lighting in a hidden window. It compares the dry picture with one showing spray at
native resolution and at 200%. Use `GT3R_TEST_GPU=debug` with the bundled SDL for SDL's
GPU checks. On a Linux machine with Mesa's software Vulkan driver and the Khronos
validation layers installed, the same test runs under Xvfb.

```bash
GT3R_TEST_GPU=debug SDL_ASSERT=abort SDL_GPU_DRIVER=vulkan \
  VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
  VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
  xvfb-run -a build/gt3r_tests render_gpu_cinema_spray
```

Check the output for validation errors as well as the test result. The Vulkan layer can
report an invalid binding or missing barrier even when the driver finishes the frame.

`render_gpu_rt_pipelines` checks the ray tracing pipelines the same way: `GpuContext::prepare_cinema`
builds one set for the device on its thread, after the optional passes' own and only when ray tracing
is on. Races draw the shadow maps until they are ready. `--shot`, `--benchmark` and the device test
wait for them (`GpuContext::wait_for_ray_tracing`).

## Frame structure

```
App::init
  GpuContext::create(window)          SDL_CreateGPUDevice(SPIR-V | MSL)
    SDL_CreateGPURenderer(device, window)   2D renderer on the same device;
                                            it owns the swapchain
  (failure) -> SDL_CreateRenderer(window, nullptr), 2D only

each frame (App::iterate)
  (gamma not 1) GammaPass::begin          the 2D renderer draws into a window-sized target
  Ui::clear
  Screen::render
    View3D::draw(rect, camera, models)    own command buffer:
      render pass -> offscreen RGBA8 (+MSAA resolve, +depth)
      submit
      SDL_RenderTexture(wrapper)          wrapper = SDL_Texture around the GPU texture
    ui.text(...)                          UI on top
  (gamma not 1) GammaPass::end            that target onto the window through gamma.frag
  SDL_RenderPresent                       2D command buffer, submitted after ours
```

The 3D views render into offscreen textures. Each view's command buffer is
submitted before the 2D renderer's, so GPU ordering is guaranteed. The 2D
renderer then composites the view as an ordinary texture
(`SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER`). This means:

- Several 3D views per screen work (e.g. a car preview inside a menu).
- `--shot` and F12 (`SDL_RenderReadPixels`) include the 3D layer without
  extra code.
- HiDPI: the offscreen target is sized in physical pixels (logical
  rectangle × logical-presentation scale), so 3D stays sharp at 640×360 UI
  scale.
- Resizing is handled lazily: the target is recreated when the pixel size
  or MSAA level changes.
- The player's gamma (`[video] gamma`, `render::GammaPass`) is the one pass over the whole
  frame. At 1, the default, it does not run and the frame goes to the window as before.
  Otherwise the 2D renderer draws the frame into an RGBA8 target the window's size (wrapped
  like a 3D view's, `render::wrap_texture`, with the window's logical presentation), and
  before the present draws it over the whole window with `gamma.frag`,
  `out = in ^ (1 / gamma)` per channel: on SDL_GPU as the GPU renderer's own fragment shader
  (`SDL_GPURenderState`, in the frame's command buffer, so in order); on OpenGL ES, whose 2D
  renderer takes no shaders, directly to the window via `gles::draw_present_shader`. The
  GLES program must link before redirecting a frame. If the direct draw cannot start later,
  SDL copies that frame to the window without gamma. UI text in the target is rasterised
  at the window's pixel size, as on the window (`render::drawing_to_window`), so the frame
  matches one drawn to the window exactly. Screenshots are read before the pass, so they keep
  GT3's colours (`GT3R_SHOT_GAMMA=1`: after it, as shown). There is none in VR (the canvases go to the headset as they are) or without the 3D
  renderer.
- The main view's targets are sized for the dynamic scale's ceiling
  (`GpuContext::render_ceiling`) and each frame draws its picture into their
  top-left corner (viewport and scissor), which the 2D renderer upscales with a
  source rectangle half a texel short of the unused part. The post passes map
  each picture they blend (the last frame, the dissolve's frozen one) from the
  scale it was taken at. Recreating the targets at every 5% step would stall
  a Moto G Power 2024 for 90–440 ms each time (SDL allocates a new image per
  target for every frame in flight); with the fixed size, 15 steps in one race
  had a worst frame of 29 ms. `GT3R_DYN_CYCLE=<seconds>` sweeps the scale from
  its ceiling to 50% and back (also in `--shot` runs) for checking.
- A view allocated above 100% reuses its color and depth targets across frames. Its optional
  lighting and post-processing passes (`CinemaPass`) follow the same rule, including their
  half-resolution targets. This keeps SDL from allocating another set for each frame in flight.
  The rule follows the allocation even when dynamic resolution drops below 100%. Native, smaller
  and fixed-size views still allow cycling when overwriting a target. A pass that loads the
  previous contents always keeps the same texture.
- A still scene (a paused race; off unless the game asks): `GpuContext::set_scene_still`, said again
  each frame, has `View3D::draw`, `render_env_cube` and `render_offscreen` compare everything they are
  drawn from with the frame before (`View3D::unchanged`): the camera, every field of the items and the
  options and what their pointers point to, the targets' size, the context's settings, the pictures they
  sample (`GpuContext::target_drawing`) and `render::gpu_changes`, which every upload and every change to a
  `GpuModel` raises. All of it the same: nothing is drawn, and `draw` lays its last picture over the frame
  again. The game still builds its items each frame, so its own state goes on as if the scene had been
  drawn. A new field of `DrawItem` or `DrawOptions` is compared without being listed. Every half second
  (`GpuContext::kStillNs`) one frame is drawn and uploaded whatever is the same, so a change that none of
  this sees is in the picture by then. Every event of the app, the display and the window, and new
  samplers, count as a change. Drawn each time all the same: a view with an optional pass, a dissolve, a
  trail, a snapshot or photo mode's mean, one that samples a texture whose contents nobody counts, and
  everything in a headset, on OpenGL ES or with shader mods. The dynamic resolution and the car detail do
  not judge the frames of a scene that is held (`holding_scene`). Test `render_gpu_still_scene`.
- Photo mode's motion blur (ours; RACE.md "Pause"): `DrawOptions::accumulate` = Add lays the
  finished picture over a running mean at 1 / k (the k-th since `View3D::reset_accumulation`;
  `encode_resample` into a target-sized texture of `GpuContext::accum_format`: RGBA16F where the
  device renders to it, the color format otherwise, and on OpenGL ES only with
  `EXT_color_buffer_half_float` or `EXT_color_buffer_float`), then copies the mean into the
  picture that is shown. Show copies the kept mean again without drawing the scene (a new size
  starts a new mean). The mean is never cycled; its passes are single-sample, without depth.
  In an RGBA16F target the mean is kept in linear light: each picture is decoded from the sRGB
  curve as it joins and the mean encoded again as it is shown (`View3D::accum_linear`); an 8-bit
  target averages the encoded values.

**SDL version:** this needs SDL ≥ 3.4 (`SDL_CreateGPURenderer`, wrapping GPU
textures). The code compiles against 3.2 (guarded by
`SDL_VERSION_ATLEAST(3, 4, 0)`) and then runs 2D-only. The build, CI and
Android all fetch `release-3.4.22` (`cmake/Dependencies.cmake`); the VR builds
take a pinned commit of SDL's 3.6 development branch ([VR](VR.md#building)).

## Fallback

`GpuContext::create` returns nullptr, and the app logs it and continues
2D-only, when:

- SDL is older than 3.4;
- no GPU backend accepts SPIR-V or MSL (e.g. a PC without Vulkan drivers: we
  don't ship DXIL yet), and OpenGL ES 3.0 is not there either ([OpenGL ES](#opengl-es));
- device, renderer, shader or sampler creation fails;
- the user disabled it: `[video] gpu = 0` in `config.ini` (Settings → Display →
  3D renderer → Off), or `--no-gpu`.

`App::gpu()` is nullptr in that case. Screens must check it.
The model viewer (`ModelViewerScreen`) shows the list and statistics with a
"3D renderer unavailable" note.

A GPU device lost while running (Vulkan's `VK_ERROR_DEVICE_LOST`, which SDL
reports only in its error text) does not come back: `App::iterate` closes the
game with a message.

## Configuration

| `config.ini [video]` | Command line | Default | Effect |
|---|---|---|---|
| `gpu` | `--no-gpu`, `--gles`, `--gles-driver` | auto | Settings → Display → 3D renderer. `auto`: SDL_GPU, then OpenGL ES where built in (Windows, Linux); `gles`: OpenGL ES first; `gles_driver`: OpenGL ES first, on Windows the driver's rather than ANGLE; `0`: 2D only. Takes effect after a restart |
| `msaa` | `--msaa N` | auto: the benchmark's, else 4 (desktop), 2 (Android: phones, tablets, Quest) | auto/1/2/4/8, the nearest the device offers: a missing 2x becomes 4x (Mali GPUs offer 1x, 4x and 8x only; on a Galaxy A15 4x cost about 5 points of dynamic resolution), other missing levels the next lower. Phones default to 2x: on a Moto G Power 2024 (Trial Mountain, 6 cars, fixed 60% scale) 4x cost about 19% of the frame and 2x about 3% vs off, and with 4x dynamic resolution sat at its 50% floor. See `platform::default_msaa` |
| `vsync` | | 1 | Present with vsync |
| `aspect` | | 16:9 | Settings → Display → Aspect ratio: the game area of the game's own screens (`Screen::follows_aspect`: its menus, races, movies), 360 UI units tall and 640 (`16:9`), 480 (`4:3`) or the window's shape (`fill`, 480 to 1440 wide) across, letterboxed into the window (`App::layout_ui`, `platform::game_width`). Our own screens keep the 640×360 space or the whole window. 3D views are Hor+ (the vertical FOV is fixed). The race HUD keeps GT3's 640×448 layout in the middle and pushes the elements GT3 pushes in its 16:9 option to the game area's sides: 106.667 frame units on 16:9, more with `fill`, none at 4:3 (GT3's 4:3 layout). Always 16:9 in VR, where Settings has no such row |
| `gamma` | | 1 | Settings → Display → Gamma, 0.50..2.00 in steps of 0.05 (`render::parse_gamma` clamps the file's value): the whole picture through `out = in ^ (1 / gamma)`, higher brighter ("Frame structure"). 1 removes the key, and Settings shows a "Reset gamma to 1.00" row while it is not 1. The pass costs a window-sized target (SDL keeps one per frame in flight) and a full-window draw a frame |
| `frame_rate_target` | | 60 (Android phones, tablets), unlimited elsewhere | Settings → Display → Frame rate target offers `30`, `60`, `90`, `120` and `unlimited`. Older `limit_60fps` settings read as 60 (on) or unlimited (off). At 30 fps, `App::apply_frame_limit` requests 60 updates per second. `App::iterate` samples input and updates the game before `DrawClock` decides whether to draw. FPS and automatic quality use elapsed time between drawings. Film replays and fixed-clock captures keep one update per picture. Unlimited respects both VSync and automatic thermal control. The headset sets the pace in VR. While the player has the window minimized or hidden, `App::follow_window` draws 10 pictures a second and leaves the updates at their rate (`render::unseen_rates`); `render::unseen` lists the runs that keep drawing in full. A window that is only covered is drawn as usual. |
| `thermal` | | auto | `auto` or `off` on Android phones and tablets (Settings → Display → Thermal control). See [Thermal control](#thermal-control). |
| `show_fps` | | off | `on` (Settings → Display → FPS counter): the frames drawn per second, averaged over about half a second, at the top left of the window over everything; on our own screens (`Screen::adaptive_ui`), whose header runs along the top, at the bottom right (`App::draw_fps`). In the safe area on phones, on the virtual screen in VR |
| `car_detail` | | auto: the benchmark's, else full (desktop), high (Android, iOS) | Settings → Display → Car detail in races (`App::car_detail`, `render::car_detail_setting`; without it, an earlier `full_car_detail = on` reads as full, `off` as original): `original` the LODs by size on screen (`race::car_lod`); `high` LOD 0 for more cars than GT3's rule gives it while the frame rate holds ([Automatic car detail](#automatic-car-detail)); `full` every car at LOD 0 in every view, the mirrors and the wet road's reflection too. On a Galaxy A15 (Trial Mountain, 6 cars) every car at LOD 0 drew 32% more triangles and 25% more draw calls: +1.4 ms a frame at a fixed 70% scale with `gpusync=1` (+0.7 ms of it CPU) |
| `showroom_wheels` | | on (desktop), off (Android, iOS) | Settings → Display → Showroom wheels in races: race cars' LOD 0 wheels are the menus' (`menu/cars` rim and 256x128 tyre texture, a fitted wheel's `menu/wheel/<label>`, 30-segment tyres; `CarModelOptions::showroom_car`, `App::showroom_wheels`); a spinning rim is blurred by turned copies of itself (`DrawItem::spin_turn`, [RACE](RACE.md)); off: GT3's race wheels. About 5,200 more triangles a car at LOD 0 (median rim 1,413 triangles against 112), more while the rims spin (a six-car grid at Trial Mountain, 2560x1440: 96K to 400K triangles, about 0.4 ms of GPU and 0.3 ms of CPU a frame on an M4 Pro), and each car reads its `menu/cars` file when the race loads |
| `car_reflections` | | auto | Settings → Display → Car reflections (`App::car_reflections_on`). Automatic follows this GPU's benchmark and otherwise defaults to On. Off substitutes a sky and ground gradient for the race's live scenery map. The reflection method stays independent. The display log and replay benchmark report the effective setting. |
| `car_reflection_method` | | auto | Settings → Display → Car reflection method (`App::car_reflections`, `render::car_reflections_setting`, render/car_reflections.h): how the cars' reflection passes are weighted by the frame alpha the passes under them wrote. `pixel`: per pixel (`CarModelOptions::frame_alpha_reflection`), the full 0x80 in a stencil bit (`PipelineKey::stencil`); the GPU context is created with a depth-stencil format (`GpuOptions::stencil`, D32S8 or D24S8; not on OpenGL ES, where it is drawn per triangle). `triangle`: the decoder's per-triangle estimate (`gtm1::Options::weighted_reflection` alone), no stencil. `auto`: pixel on computers, triangle on phones and tablets. Per pixel cost about 0.1 to 0.5 ms of GPU time a frame on an M1 Max. Cars take it as they load (a race's as it starts, the GT mode menus' cars as they are next shown); the stencil is chosen at the start, so pixel from a start without one shows "after a restart" |
| `scenery_sort` | | auto | Settings → Display → Scenery draw order (`App::scenery_sort`, `render::scenery_sort_setting`, `GpuContext::scenery_sort`): `on` (Grouped) draws each run of solid scenery in the color pass grouped, its surfaces without cutouts first, then by model, pipeline and texture (`View3D::encode`); `off` (Game's order) draws it in the model's order, so distant surfaces at equal depth resolve as the game draws them. `auto`: on for phones and tablets, off on computers. On a Galaxy A15 (Mali-G57) it saved up to about 1.7 ms of a 36 ms frame on the heaviest courses and nothing measurable on the others; Adreno GPUs, whose early depth test (LRZ) depends on solid surfaces coming first, gain more. Taken from the next frame |
| `sharp_menu_models` | | on | Settings → Display → Sharp cars and prizes in menus: the menus' 3D models at the screen's resolution over the 640 x 448 art (`menu::MenuCanvas`, `App::menu_model_size`); off: drawn into the page like the art. Phones and tablets keep models with depth of field (license cards, trophies) in the page: their passes at screen resolution take a whole frame |
| `heat_haze` | | off | `on` (Settings → Display → Heat haze in replays): the replays' heat haze lenses (`race::HeatHaze`, `DrawOptions::haze`; [RACE](RACE.md#passes-after-the-3d-picture)). Off by default: in a sharp picture the lenses, sliding across panning shots and jumping where they wrap, read as jitter rather than GT3's soft shimmer |
| `replay_vignette` | | on | `off` (Settings → Display → Vignette in replays): no replay vignette (`RaceScreen::add_screen_passes`, `DrawOptions::vignette`; [RACE](RACE.md#passes-after-the-3d-picture)) |
| `replay_trail` | | on | `off` (Settings → Display → Motion trail in replays): no trail in replay view mode 1 (`DrawOptions::trail` stays 0; presentation §G16) |
| `depth_of_field` | | off (phones, tablets), high (desktop) | `off`, `standard` or `high` (Settings → Display → Depth of field in replays, `App::depth_of_field`). `standard` builds GT3's own small pictures at any size (`DrawOptions::DepthOfField::pyramid`), `high` builds them at the picture's own resolution above 448 lines. A Moto G Power 2024 on a Super Speedway replay: off 40.4 fps, standard 28.2, high 16.3. At 900 lines the two look alike at normal size (0.5 to 1.5% of pixels more than 8 levels apart); at 1440 lines `standard` shows blocky |
| `weather_effects` | | auto | Settings → Display → Weather effects: how much of a mod course's `[weather]` (MODDING.md "Weather"; `race/weather.h`, [RACE](RACE.md#weather)) the race shows, from the next race. `full`: up to 4,000 rain streaks a view at `rain = heavy`; `reduced`: up to 2,400; `off`: no rain, no flashes, no darkness, no weather sounds. `auto`: full on computers, reduced on phones and tablets (`render::weather_effects_level`). The streaks are one item a view, its quads written on the CPU each frame (36 bytes a vertex: 576 KB a view at full, 346 KB at reduced) and drawn after the scene with its depth, alpha-blended without depth writes; the darkness and the flash are two or three screen-sized quads in the overlay. A course without `[weather]` draws nothing more |
| `gpu_debug` | | 0 | Backend validation layers (OpenGL ES: GL error checks kept) |
| `anisotropy` | | 4 | 1 (off), 2, 4, 8 or 16: the mipmapped samplers' anisotropy (not the `no_mips` ones). A GPU without anisotropic filtering gets none (`GpuContext::anisotropy_supported`; OpenGL ES: without `GL_EXT_texture_filter_anisotropic`), and OpenGL ES caps it at the context's limit (`GpuContext::sampler_anisotropy`) |
| `texture_compression` | | off | Settings → Display → Texture compression (`App::texture_compression`): `GpuModel` textures of 512 x 512 and up, with mipmaps, sides in fours and every texel opaque, are encoded on the CPU (`render/block_compress.*`) as the first of BC7, ASTC 4x4 and BC3 the device offers and draws right. Offered is not enough: the first time the setting is on, `GpuContext::check_block_format` uploads a picture of known texels as a model's texture is, draws every mip level (`texture_check.frag`), reads it back and compares; a format drawn wrong is passed over for the next, and with none left textures stay uncompressed. The log has each result (`Texture compression: BC7 checked, off by 9 at most`). `GT3R_TEXTURE_FORMAT=BC7`, `ASTC 4x4` or `BC3` allows only that one (testing). Pictures with alpha below 255 stay RGBA8: cut-outs and reflectivity are compared with exact values, which a block of clear and solid texels does not keep |
| `render_scale` | `--render-scale X` | auto | 0.5..4.0: 3D views render at this fraction of their on-screen pixel size and are scaled (linear) when composited; UI and HUD stay native. After [calibration](#device-test), `auto` starts at the measured pixel count. Otherwise it starts at 1.0 on desktop and on Android/iOS at about 900 lines of the 16:9 game area (e.g. 0.63 on a 2560×1600 tablet, 0.70 on a 2856×1280 phone). Above 1 (supersampling) within `platform::supersample_limit`: 16384 pixels a side per view, the largest 2D texture SDL_GPU assumes (400% up to 4096 pixels across, 320% of 5120×2880); no memory cap, and like any 3D resolution it costs frame rate unless dynamic resolution is on. Supersampled targets are not cycled: SDL keeps a cycled target once per frame in flight, and 400% of 3840×2160 with 4x MSAA then took over 20 GB, which SDL's Vulkan backend put in system memory (it only warns, once per device) on a 10 GB RTX 3080: about a frame a second. Uncycled (about 5 GB), the 3080 draws it in 29.9 ms a frame, 10.3 ms with MSAA off; an M4 Pro draws 400% of 2560×1440 at 48–55 fps (42–46 cycled). A picture over twice the on-screen size is halved first by a linear `SDL_BlitGPUTexture` (each pixel a 2×2 mean), so the composite's linear filter misses no texel. A view whose supersampled targets cannot be created steps down to 75% of that size per failed frame, at most to native. See `src/platform/render_scale.*` |
| `dynamic_resolution` | | on for phones, tablets and calibrated Auto, otherwise off | Settings → Display → Dynamic resolution: `render_scale` becomes the ceiling (with `auto`, the screen's full resolution up to 1440 lines of the 16:9 game area, `platform::dynamic_ceiling`; it starts at the calibrated or default `auto` size, or with `auto` where the last race's scale ended, `[video] dynamic_start`, saved when a race ends and when the app goes to the background and cleared when 3D resolution or dynamic resolution change; a manual 3D resolution always starts at its own value) and `render::DynamicScale` lowers the 3D scale in 5% steps (to 0.5, or the [device test](#device-test)'s floor down to 0.35) when frames miss the target while waiting on the GPU, and steps back up when they keep it. Target: 60 fps, or the first whole number of refreshes at or above 1/60 s with vsync (45 fps on 90 Hz). Judged each second; the 5 s after a load or pause are skipped. Calm on purpose (each change is a visible twitch, each missed refresh a judder): it steps down when frames keep missing a refresh (3 in a second) or are slow on average, skips the second after a step down, and steps up only after 5 s without a miss; a step up that misses is undone and not retried for 1, then 2, then 3 minutes. Slow frames that do not wait on the GPU in present get a one-second trial at the size that would keep the target were they the GPU's, once a minute: some drivers hold the CPU for the GPU before present (an Adreno 650 under High reflections: 3% of the second in present, 35 fps at 100% and 60 at 50%); faster there, they count as the GPU's for the next minute, else the size is put back. Off for `--shot`, `--render-scale` and VR. A Galaxy A15 on Tokyo R246 (6 cars): 50–75%, 42–49 fps |

## Shaders

Shaders are authored once in Vulkan GLSL (`src/render/shaders/model.vert`,
`model.frag`; `present.vert` / `.frag` are VR's present pass, [VR](VR.md), and `present.vert` also draws the cinema
passes' full-screen triangle; `gamma.frag` /
`.vert` the player's gamma, "Frame structure"; `no_color.frag` the depth reset, "GT3 lighting") and
compiled **offline**. The outputs are committed, so CI and
the Android Gradle build need no shader tools:

```
GLSL --glslangValidator--> SPIR-V --spirv-opt--> SPIR-V   (Vulkan; -O's passes less redundancy elimination)
SPIR-V --spirv-cross--msl-> MSL     (Metal, compiled from source at runtime)
SPIR-V --spirv-cross--es--> GLSL ES 3.00 (OpenGL ES 3.0: gpu_gles.*)
```

To regenerate after editing a shader:

```bash
brew install glslang spirv-tools spirv-cross     # or the LunarG Vulkan SDK on Linux/Windows
python3 src/render/shaders/compile_shaders.py model.vert cinema_aux.frag
```

Pass the filenames of the sources you changed. Each one rebuilds all its variants.
Omit the filenames to regenerate everything, including after a change to the generator
or shader tools. Unchanged headers keep their timestamps, so the next build can
reuse the objects that include them.

This writes `src/render/shaders/generated/model_{vert,clip_vert,frag,frag_plain,frag_filter,frag_resample,frag_fx}.h` (`model_clip_vert`
is `model.vert` with `CLIPPED` defined: the corners of the triangles GT3 clips at the guard
band, see "GT3 lighting"): a 4-byte aligned SPIR-V byte array, the MSL source (entry point `main0`) and the GLSL ES
source with its uniform block and sampler names in slot order (GLSL ES 3.00
has no binding qualifiers, so `gpu_gles.cpp` binds them by name). The GLSL ES
vertex shader flips y and remaps depth to GL's clip space. `model_{vert,frag}_copy.h`
are the same sources built with `SPIN_COPIES` (`DrawItem::spin_turn`, `PipelineKey::spin_copy`);
their GLSL ES fragment shader also has `NO_SAMPLE_MASK` (GLSL ES 3.00 has no `gl_SampleMask`).

SDL_GPU binds read-only storage textures as sampled images in Vulkan. The spray grid
reads them with `texelFetch` on a samplerless `texture3D` in set 0. Its writable
`image3D` is in set 1. On Metal the output texture follows the inputs in the same
texture slot list. CMake patches the fetched SDL to include compute shaders in the
Vulkan barriers for textures changing to or from sampler use (`sdl-vulkan-compute-sampling.patch`).

`model.frag` builds in several sizes. `model_frag_plain.h` (`PLAIN`, `PipelineKey::plain`) draws
most of a race's pixels: the texel, GT3's per-vertex lighting and fog, and the road sheen, with the
GS's sums. `model_frag_filter.h` (`PLAIN` and `GS_FILTER`, `PipelineKey::gs_filter`) is the same
with the GS's filter, for the wet road's blur and composite (`DrawItem::gs_bilinear`).
`model_frag_resample.h` (`RESAMPLE`, `PipelineKey::resample`) draws the depth of field's pictures
and layers and nothing else. `model_frag.h` adds the cars' reflection passes, the prize scenes'
sphere maps and the post pass, and `model_frag_fx.h` (`FX`, `PipelineKey::fx`) the wheel spin blurs
and the heat haze.
Code in a shader slows every fragment on phone GPUs even where a uniform skips it, and an Adreno 6xx suffers
most: on Tahiti Maze a Nokia G50 (Adreno 619) took 38.0 ms a frame with one shader for everything,
28.0 ms with the rare sampling apart, 19.2 ms with the plain draws apart too. The floors of the
GS's sums cost little on their own (17.7 ms with them, 16.3 ms without). The SPIR-V goes through
`spirv-opt -O`, which those drivers do not make up for (28.0 to 22.3 ms for `model_frag` alone,
19.2 to 17.7 ms with the plain draws apart); the MSL and GLSL ES come from the unoptimised
module. `compile_shaders.py` runs `-O`'s passes as a list without `--redundancy-elimination`: an
Adreno 650 (Galaxy Tab S7) compiled the code it leaves wrong, `model.frag`'s normals off across
whole triangles.

Binding conventions follow SDL_GPU's rules:

- Vertex uniforms: `set = 1`.
- Fragment textures/samplers: `set = 2`.
- Fragment uniforms: `set = 3`.
- MSL uses `--msl-decoration-binding`, so `[[buffer(0)]]`, `[[texture(0)]]`
  etc. match SDL's Metal slots. Vertex buffers start at 14 and are handled
  by SDL.

**D3D12 (DXIL)** is not generated yet: `dxc` is not readily available on
macOS. On Windows, SDL picks Vulkan because we only offer SPIR-V and MSL. To
add D3D12 later:

1. Run `spirv-cross --hlsl --shader-model 60` on the SPIR-V. Remap the
   bindings to SDL's D3D12 spaces: vertex `b0, space1`; fragment
   `t0/s0, space2` and `b0, space3`.
2. Compile with `dxc -T vs_6_0/ps_6_0` and add `SDL_GPU_SHADERFORMAT_DXIL`
   to the device and `make_shader`.

## Shader mods

Players' own post-process passes (docs/MODDING.md "Shader mods") are the one place shaders are
compiled while the game runs. `render/shader_compiler.*` does at runtime what `compile_shaders.py`
does at build time: glslang (GLSL 450, Vulkan rules) to SPIR-V 1.0, then SPIRV-Cross to MSL 2.0
(entry point `main0`, bindings renumbered to SDL_GPU's Metal slots) and GLSL ES 3.00 (high
precision, its block and sampler names in slot order). No SPIRV-Tools optimizer: the passes are
small. Both libraries are fetched by `cmake/Dependencies.cmake` (`GT3R_SHADER_MODS`, on except for
the web build); without them the passes are listed but not drawn.

- **Sources.** `Vfs::scan_mods` reads `[shader] passes` and `[shader.parameters]` from `mod.ini`
  (`ModInfo::shaders`, `shader_params`; `render/mod_shader_source.h`), and `Vfs::shader_passes()`
  lists the active mods' passes, lowest priority first. The app hands them to
  `GpuContext::set_mod_shaders` when a disc opens and whenever the mods change.
- **Prelude.** `mod_shader_prelude` declares the pass's inputs (`gt_uv`), output (`gt_out`), the
  previous pass's colour, original colour and optional depth (set 2, slots 0–2), its uniform block
  (set 3, `ModShaderUniforms`, 128 bytes) and a `#define` naming each parameter's slot. A `#line 1` before
  the body keeps the compiler's messages on the file's own lines; a `#version` of the body's own
  is blanked.
- **Building.** `ModShaders` compiles the passes on a thread and, on SDL_GPU, creates their
  shaders and pipelines there too; on OpenGL ES (`gles::active()`: objects on the main thread)
  `ready()` creates them on the first frame after. `GpuContext::warm_progress()` counts the passes
  with the warm-up's pipelines, so the "Building shaders" page waits for them. The vertex shader is
  a triangle from the vertex index (as `gamma.vert`), drawn with a three-index buffer, which both
  backends take.
- **Drawing.** `View3D::present` draws the chain over the finished picture (`color_`, after the
  post passes, `CinemaPass` and photo mode's mean) into `mod_a_` and `mod_b_` in turn (target-sized,
  made on first use; `mod_b_` only for two passes or more), at the picture's used size, and
  composites the last one. The fused grade is off on those frames, so `color_` is graded before
  the passes. `read_picture` and the `GT3R_CAPTURE3D` capture read the picture shown, so photos
  and exported videos include the passes.
- **Menu cars.** By default only opaque views drawn once get the passes, with the final alpha
  ignored. `DrawOptions::ShaderMods::MenuCar` also runs them on each showroom sample and during
  fades. The prelude wraps the mod's `main` so the last pass can restore the view's coverage or
  transmission from `gt_scene_tex`. A transmission picture adds its colour directly to the page,
  so the shader's change to the colour is weighted by coverage. The floor mirror stays separate.
- **Depth.** SPIRV-Cross reports the samplers reachable from `main`. Keep the binding numbers
  through the last active sampler. Slot 2 in any successfully built pass makes the chain request
  depth. `View3D` reuses the auxiliary depth returned by this draw's `CinemaPass::encode` or,
  at 1×, keeps the scene depth through the last pass that attaches it. With MSAA and no auxiliary
  depth, `encode_mod_depth` draws the scene once at one sample using the particle depth pipelines
  and the full scene's mesh selection. It borrows `mod_a_` as a discarded colour attachment.
  All passes fetch the same depth by pixel within the used rectangle, regardless of target capacity.
  `gt_depth` converts reversed Z to positive view depth with the projection's p23 / (Z + p22).
  Photo mode keeps the last displayed sample's depth when showing the accumulated colour again.
- **Cost.** Each pass draws one full picture. The chain uses up to two picture-sized RGBA8
  targets per view and, for the MSAA fallback only, a single-sample depth target. Colour-only
  chains request no depth work. Run `GT3R_TEST_GPU=debug build/gt3r_tests mod_shader` for a
  readback check with dynamic resolution, glow, MSAA and Cinema.

## OpenGL ES

PCs whose GPU SDL_GPU cannot drive (no Vulkan driver: NVIDIA GeForce 400/500,
Intel HD 2000–4000, AMD Radeon HD 2000–6000 and their laptop versions) get the
3D renderer on OpenGL ES 3.0, the feature level of Direct3D 10 hardware.
`src/render/gpu_gles.*` implements the SDL_GPU calls the renderer makes on it;
builds with `GT3R_GLES` (Windows and Linux by default) include it.

- **Routing.** `gpu_gles.h` maps those SDL_GPU calls onto `gpu_gles.cpp`
  (macros, so the renderer's code is the same on every backend), which hands
  each one on to SDL unless the OpenGL ES device is in use (`gles::active()`).
  `GpuContext::init` tries SDL_GPU, then OpenGL ES; `[video] gpu = gles`
  (`--gles`) turns the order round.
- **Context.** SDL's GLES2 2D renderer owns the OpenGL ES 3.0 context; 3D views
  render into GL textures it composites
  (`SDL_PROP_TEXTURE_CREATE_OPENGLES2_TEXTURE_NUMBER`), as on SDL_GPU. Every
  call that touches GL first flushes the 2D renderer (which also drops its
  cached GL state) and leaves the state it expects. On a window that has no GL
  yet, SDL sets it up and asks for OpenGL ES 2.0, so a 2.0 context gets one
  more try with 3.0. The GL functions come from the context
  (`SDL_GL_GetProcAddress`, with the Khronos headers in `third_party/khronos`).
  Unless `gpu_debug` is on, the context skips GL error checks where it offers
  that (`SDL_GL_CONTEXT_NO_ERROR`): less work per call, mostly in ANGLE.
- **Windows: ANGLE.** With `libEGL.dll` and `libGLESv2.dll` next to `gt3r.exe`,
  SDL takes ANGLE (OpenGL ES on Direct3D 11, on any Direct3D 10.1 GPU) over the
  driver's own OpenGL ES (`SDL_HINT_OPENGL_ES_DRIVER`), and ANGLE draws
  straight into the window's swap chain instead of copying each frame there
  (`EGL_ANGLE_experimental_present_path`). Settings → Display → 3D renderer →
  OpenGL ES (driver) (`[video] gpu = gles_driver`, `--gles-driver`) asks for the
  driver's instead; SDL still uses ANGLE for a driver without OpenGL ES 3.0
  contexts. `SDL_OPENGL_ES_DRIVER=0` or `1` in the environment overrides both. Release packages ship it: CI builds
  ANGLE with vcpkg's `angle` port (`packaging/angle.ps1`, kept in CI's cache), and `-DGT3R_ANGLE_DIR=<folder>` copies a
  build next to the game and into the package. Without ANGLE, NVIDIA and AMD
  drivers offer OpenGL ES 3.0 contexts themselves (NVIDIA from GeForce 400 on);
  older Intel ones do not.
- **Choices.** Settings → Display → 3D renderer lists the kinds of OpenGL ES
  that open on the computer (`src/app/gles_probe.*`): the one in use, and each
  other kind tried in a copy of the game started with `--probe-3d angle|driver`
  when the Display page first opens (it opens the device on a hidden window as
  a start would, and exits 0 when that works). A copy, because one process can
  set up only one kind of OpenGL, and a driver that crashes or hangs there
  takes only the copy down (no answer in 10 s counts as no). The choices appear
  once the copies answer, in about a second; the setting's own choice stays
  listed, marked as not available, when it does not open.
- **Laptops with two GPUs.** `gt3r.exe` exports `NvOptimusEnablement` and
  `AmdPowerXpressRequestHighPerformance`, so OpenGL ES runs on the fast GPU
  rather than the integrated one (SDL_GPU picks it itself).
- **Conventions.** Render targets keep SDL_GPU's layout (top row first) and
  depth range. The GLSL ES vertex shaders flip y and the backend flips the
  front face to match. With `EXT_clip_control` the backend uses [0, w] during
  draws and skips SPIRV-Cross's z remap. Otherwise the remap to [-w, w]
  costs precision at long range. Trackside TV shots then raise the near plane
  with focus distance, capped by GT3's guard plane and 2 m. On a clear shot
  the near plane can advance with the square of the focus distance, up to
  four times the guard distance or 6 m, whichever is closer. A nearby car
  or a possible intersection with the course's occluder boxes keeps the
  shorter limit. The OpenGL ES startup line reports `EXT_clip_control` or
  `remapped depth`.
- **Passes.** Copy passes and blits (`glBlitFramebuffer`, linear for the
  supersampled picture's halving) run immediately. Render passes are recorded
  and run at `SDL_EndGPURenderPass`: all uniform data pushed for the pass goes
  up in one buffer upload (bound per draw with `glBindBufferRange`), and the
  draws replay with only the state that changes. With base vertex draws
  (OpenGL ES 3.2, `OES_` or `EXT_draw_elements_base_vertex`) the vertex
  attributes stay put; without, their offsets move by the draw's vertex offset.
  Multisampled targets are renderbuffers resolved with `glBlitFramebuffer`
  (into a cube face for the environment map). Fences wait for the whole GPU
  (`glFinish`); only screenshots and readbacks use them.
- **One thread.** GL objects belong to the context, on the main thread, so
  `GpuContext::warm_pipelines` builds nothing ahead on OpenGL ES.

The log names the context: `OpenGL ES: <GL_VERSION>; <GL_RENDERER>`, e.g.
`ANGLE (NVIDIA, ... Direct3D11 vs_5_0 ps_5_0, ...)` for ANGLE, and so does
Settings → Display → Graphics driver.

Measured (2026-10-31, `--shot` runs of a 6-car Trial Mountain race, 1280×720,
4x MSAA, vsync off): on an RTX 3080 with an i7-12700K, ANGLE and NVIDIA's own
OpenGL ES 3.2 take the same 1.9–2.8 ms a frame (1.3–2.1 ms of it the scene
draw on the CPU) and Vulkan 1.3–1.6 ms (0.7–1.0); on an Intel HD 520 (Mesa
25.2) OpenGL ES takes 19–26 ms and Vulkan 25–28. The pictures match Vulkan's:
0.2% of the pixels differ by more than 16 of 255, along the edges of
alpha-tested foliage (texture sampling differs between the APIs), and none on
the HD 520.

## Materials

There is one shader pair. Per-primitive state comes from
`scene::PrimitiveFlags`:

| Flag | Pipeline / shader effect |
|---|---|
| none | opaque, back-face culled (CCW = front), depth write |
| `kAlphaBlend` | src·α + dst·(1−α), drawn after opaque, in model order |
| `kAdditive` | src·α + dst, drawn after opaque |
| `kAlphaTest` | `discard` if α ≤ `Primitive::alpha_ref` when ≥ 0 (the GS AREF from the node program), else `DrawOptions::alpha_ref` (0.5) / `blend_alpha_ref` |
| `kAlphaBlend \| kAlphaTest \| kAlphaFailBlend` | GS AFAIL = RGB_ONLY (course foliage, cars' soft cut-outs): drawn twice, the fragments passing the test in the opaque phase (with depth write), the failing ones blended in the blended phase without depth write |
| `kDoubleSided` | no culling; normals flipped for back faces |
| `kUnlit` | colour = texture × vertex colour, no lighting |
| `kVertexColor2x` | the vertex RGB are the GS bytes (0x80 = 128): `model.vert` scales them by 255/128 (GTM1 packets with a colour factor past 0x80; texel × colour >> 7 as on the GS) |
| `kEnvironmentMap` | placeholder reflection: sky/ground gradient mixed by `env_strength` |
| `kNoDepthWrite` | depth write off (the depth test stays on, GREATER_OR_EQUAL as for every pass) |
| `kAdditive \| kDestAlphaAdd` | GS ALPHA 0x58 (Cs·Ad + Cd): with `DrawItem::frame_alpha`, added weighted by the frame-buffer alpha (`BlendMode::DestAlphaAdd`); elsewhere plain additive (src·α + dst). The course road sheen and other blended ALPHA 0x58 course packets |
| `Material::specular_local` | the road sheen's VU program (chunk kind 4): the texel × the first light's specular only, Phong with a local viewer 2 m above the camera (× `DrawItem::modelview_scale` rules), not clamped, fogged to black (see "GT3 lighting") |
| `kAdditive \| kEnvironmentMap \| kUnlit` (or untextured) | car reflection pass (PS2 ALPHA Cs·Ad + Cd): `env_color(reflect(view, n))` × min(vertex RGB × weight, 255/128) × `DrawOptions::reflection_strength`, added with weight = vertex alpha × texture alpha. The bound texture is the base pass's texture with its UVs; its alpha is the per-pixel reflectivity (0 in cut-outs). The per-vertex weight is the primitive's reflection rows `env_c0 + env_c1 × min(V·N, 0)` (decoded from the node program), else `1 + reflection_fresnel × min(V·N, 0)`. See docs/formats/car_model.md. |
| car reflection pass with `Primitive::under_ref` ≥ 0 and `under_alpha` > 0 | over an alpha-tested pass, its failing texels weighted by the alpha under it: drawn twice, the cut-out's hole with the item's opaque passes (before the items after it: GT3 draws a car's wheels after its body, so they cover a reflection across a wheel arch's hole, which wrote no depth), the rest in the blended phase |
| `DrawOptions::env_sphere` | car reflection passes sample this 2D sphere map in eye space (GT3's kernel: s = 0.5 + 0.5 Rx / m, t = 0.5 − 0.5 Ry / m, m = \|R + (0, 0, 1)\|) instead of the cube / gradient: the menu showrooms' fixed reflection image |
| `DrawOptions::quantize_rgb5` | every fragment stored at 5 bits per channel (c8 >> 3 << 3): set while the race renders GT3's reflection map (a PSMCT16 frame buffer) into the cube, so the reflection lookup filters between quantised texels as the GS does |
| `kMultiplyDest` | GS ALPHA 0x89 (Cd·As): destination × fragment alpha (prize cup rims) |
| `kClampU` / `kClampV` | every UV of the primitive lies inside its texture on that axis (within a float step; `gtm1::mark_inside_uvs`, on every GTM1 model): sampled clamped there, so filtering never takes in the texture's far side (Midfield's pines, the Astra Touring Car's mirrored grille halves) |
| `Primitive::uv_region` | the primitive stops on a texel edge inside its texture beside different texels (a picture packed beside another: Trial Mountain's GRAN TURISMO billboards end at texel 192 of 256): `region_uv` in `model.frag` keeps the sample inside the UVs' box on interior edges (edges on the texture border 0 or 1 get no inset, since the sampler clamps there) by the filter's reach along each axis: half a texel of the mip level it reads (with anisotropy, picked from max(minor axis, major axis / taps) as the Vulkan spec does; `no_mips` textures: the base level) plus, with anisotropic taps, half the tap spread `(1 - 1 / ceil(taps))` along the major axis only (`GpuContext::sampler_anisotropy` tells it the taps). Sampling uses `textureGrad` with the unclamped screen-space derivatives so clamping near an edge does not zero the gradient and drop to the base mip level. Only such primitives carry one, as a fragment uniform: a face ending inside a continuous picture gets none, so draws keep merging |
| textured `kEnvironmentMap` with `DrawItem::sphere_map` | prize scenes: the model's own sphere map, UVs from the reflected view vector in view space (GT3's reflection kernel), vertex colour × the reflection rows |
| `DrawItem::frame_alpha` (race course scenery) | the PS2's frame-buffer alpha: every pass writes its fragment alpha unblended (`AlphaWrite::Write`; `kKeepAlpha` = FBMSK 0xFF000000 keeps it), `kAlphaOnly` passes (FBMSK 0x00FFFFFF shadow masks) write only the alpha, and the road sheen is added as Cs·Ad (`BlendMode::DestAlphaAdd`, GS ALPHA 0x58). `kAlphaOnly` primitives of other items are not drawn |
| `kDestAlphaTest` (car reflection passes) | GS TEST.DATE with DATM 0: drawn only where the frame alpha < 0x80. The fragment is discarded where its weight (texel × vertex alpha) reaches 0x80 (`output_mode.w`); the 0x80 an earlier reflection pass leaves is the decoder's part (it drops the triangles the pass repeats). See docs/formats/car_model.md |
| `kDepthOnly` | GS FBMSK 0xFFFFFFFF with depth writes on: only the depth is written (`PipelineKey::depth_only`, colour write mask 0), in the blended phase in model order (car glass drawn without depth writes gets its depth after its reflection) |

`View3D::render_env_cube` renders the six faces with the standard cube-map frames
(the sampler's convention: row 0 of a side face is +Y, of +Y / -Y it is -Z / +Z)
in SDL_GPU's top-row-first order. OpenGL's usual face table (up -Y for the side
faces) assumes bottom-up rows; used here it turned every face half a turn, so
surfaces facing down reflected the sky and those facing up the black below the
horizon.

The faces are drawn with one sample whatever the MSAA setting, straight into the cube's
layers (no resolve or copy), and the meshes are placed and distance-culled once for all
six. `View3D::draw_to` with `one_sample` draws a picture the same way. In a multisampled
view those passes take their own one-sample pipelines (`PipelineKey::offscreen` 5); the
frame alpha's stencil works there as in the view's own passes, only `DrawItem::half_samples`
(sample masks) is left out.

Opaque plain passes that cannot discard (no alpha test, fade or far-plane or guard-band
clipping: `PipelineKey::no_discard`) use `model.frag`'s `NO_DISCARD` variant, which has no
`discard` at all, so tile GPUs keep their early depth test for them.

Alpha is otherwise never written to the colour target (write mask RGB): the
3D view stays opaque when composited and in screenshots. When a
`frame_alpha` item wrote it, the view is composited with a colour-only blend
(the 2D frame keeps its own alpha).

Lit materials use one directional light plus ambient (`DrawOptions`), and up
to three more (`fill_*`, or `ItemLights` per item). Vertex colour is used
as-is (RGBA8 → 0..1). Decoders should map PS2's 0x80 = 1.0 convention
themselves (the GTM1 decoder does for colours that modulate a texture or feed the
lighting; a pre-lit untextured colour stays as the GS shows it, 0x80 = mid grey).
A factor can pass 1.0 (up to 0xFF = 255/128: the GS's MODULATE is texel × colour >> 7,
clamped to 255), which RGBA8 at 0x80 = 255 cannot hold: packets with a colour past 0x80
keep the GS bytes and carry `kVertexColor2x` (Trial Mountain's scenery: 31% of its pre-lit
channels are 0x90-0xBF; other US courses about 1-2%).

### GT3 lighting (primitives with a valid `scene::Material`)

The VU formula (docs/formats/car_model.md): Me + La·Ma + Σ Ld·Md·max(N·L, 0) +
Σ Ls·Ms·max(N·H, 0)^p, times the packet scale (1 or 255/128), clamped to
255/128. Textured: MODULATE (texel × lit, 0x80 = 1.0). Untextured: the GS
shows the lit byte directly (255 = 1.0), so the shader multiplies by 128/255.
As on the VU, the formula is evaluated per vertex in `model.vert` (lights and
material in vertex uniform slot 1, `VertexLighting`), with GT3's infinite
viewer (H from the view's z axis, not the direction to each vertex), clamped per
vertex to 0..255/128 and interpolated across the triangle like GS Gouraud shading:
linearly in screen space (the vertex shader writes the values times the clip w and
the fragment shader multiplies them by `gl_FragCoord.w`, which is what `noperspective`
does: a Mali-G52 driver's shader compiler crashed on that qualifier). Highlights are as
soft as the original's on its
coarse meshes, and the long course strips keep the original's shading.

The road sheen (`Material::specular_local`, chunk kind 4) runs GT3's specular-only
program instead: viewer E = the camera + 2 m along its up axis (GT3's light model
viewer (0, 2, 0) in eye space; for `DrawItem::modelview_scale` s: s² × camera + 2 s
× up), D = vertex − E, R = D − 2 (D·N) N, c = max(0, L·R / |D|)^p with the first
light only, byte = trunc(s Ls Ms c) taken modulo 256 (the GS keeps the low 8 bits),
no ambient or diffuse. `render::sheen_vertex_bytes` is the same on the CPU (tests).

Course environment passes (chunk kinds 2 and 3, `Primitive::env_kind`, items with
`DrawItem::sphere_map`) get their UVs and colour weight per vertex too, as the VU makes
them (`VertexLighting::eye_dir.w` 3 / 4 with the camera's position): kind 2 the sphere map
of the reflected view vector in view space, kind 3 GT3's panoramic lookup (the yaw from
`Primitive::env_point` or the camera's forward, `DrawOptions::panorama` = Env0
+0xEC0 / +0xEC4); then texture x vertex colour like any unlit packet. Prize scenes keep the
per-fragment sphere kernel (`params.w = 4`). See docs/formats/course.md "Lighting".

GT3 fog (`DrawOptions::fog_gt3`, course Env0) is computed per vertex too, from the
view depth W like the VU's transform: F = trunc(b' + 0.1 + (255 − b') min(W, A) / W),
b' = 255 b, fog amount 1 − F / 255, interpolated in screen space. A course whose Env0 has
no fog (b = 1) is still fogged, at F = 255 everywhere, as its packets are on the GS.

The GS works in 8-bit integers and truncates where a GPU rounds, so `model.frag` does its
sums as the GS does, in the textured passes (base, sheen, car reflections, prize sphere
maps): the filtered texel truncated to 8 bits (`gs_texel`), MODULATE = texel × colour >> 7
clamped to 255 (`gs_color`; after GT3's lighting or our own), then fog
(F C + (256 − F) FOGCOL) >> 8 (`gs_fog`: F = 255 still takes a colour past the fog colour
down a level, and a pass fogged to black, the sheen, loses one). Each result is a whole
8-bit level, which the RGBA8 target stores exactly. The blend unit still rounds its
product (Cs × As or Cs × Ad), where the GS truncates ((A − B) C >> 7 + D); a weight of 0x80
is exact either way, as on the road under the sheen. `render::gs_pixel` is the same on the
CPU (tests). With float sums the race frame came out 1 to 3 levels above the original's
(the arcade grids: 1.015 of it on average, now 0.998; Super Speedway's road 1.04, now 1.01;
Route 5's lit windows, past 0x80 and fogged after the clamp, now near the original's).

GT3's VU clips a triangle at the guard band before the GS sees it (twice the screen,
|x|, |y| = 2 w, and the projection's near and far planes: docs/formats/course.md "Lighting"), so
the colour the GS interpolates in screen space spans the clipped pieces. Items with
`DrawItem::guard_band` get the same in views with `DrawOptions::guard_near` (the race's
main views, `CameraRig::gt3_near`): the course models and the wet road's mask, which keep
their geometry on the CPU (`GpuModel`'s keep_geometry). Each frame `View3D::upload_clipped`
finds their triangles with a vertex outside, clips them with `render::guard_clip` in the order
of their vertices' positions (`render::clip_order`: a triangle that two passes list in different
orders, a lit layer over its base, is cut into the same pieces for both, so the layer still covers
the base near the camera) and uploads the corners as `ClipVertex` (the triangle's
three vertices and the corner's weights). `model.vert` built with `CLIPPED`
(`PipelineKey::clipped`) lights the three vertices, blends them and rounds a new corner's
colour bytes as the VU does. The primitive's own draw leaves those triangles out (`v_fog_w.y`,
discarded in `model.frag`) and the clipped draw drops any the GPU does not find outside, so
each triangle is drawn once. These items' vertex colour is linear in screen space as well.
`GpuModel::MeshInfo::primitive_spheres` let the CPU skip the primitives no plane can cut.
Not clipped: the mirror, VR, offscreen views and the reflection map.

GT3's far plane (`DrawOptions::far_clip`, Env0 +0x20 through `CameraRig::gt3_far`: the race's
views, the race behind the quick menu and VR) is the race view's only draw distance: a mesh
wholly beyond it is culled, the guard band clips its items there (the `+z` plane), the other
items are cut at it in `model.frag` (`v_fog_w.y` = the depth past it, as the GPU cuts at its own
far plane) and `DrawItem::far_whole` items (the cars, as GT3's cars pass drops a model whose box
reaches past it) are dropped whole. Background items are never cut, and an item's modelview
scale moves its plane: the backdrop's lies 100 times as far, where the projection's far plane is
(`CameraRig::set_gt3_far`). `GT3R_NO_FAR_PLANE=1` draws as before (2500 m, a 6000 m projection).
The backdrop is drawn whole (`in_order`, its moving nodes joined) right after the sky, and then
the depth is reset to the far value (`DrawItem::depth_reset`: a viewport quad through the
`PipelineKey::depth_reset` pipeline, compare always, no colour, `no_color.frag`: through
`model.frag`, it cost phones over a millisecond), as GT3 resets its Z before the
course (presentation §M2): the course covers the backdrop wherever its planes lie. So the
scenery draws, as GT3's does, only the nodes of the view's visibility list
(`DrawItem::nodes`, docs/dev/RACE.md): the parts a hill hides from that stretch of the track
are not drawn over the backdrop. A node changing lists fades with `DrawItem::fade`: `model.frag`
discards the pixels whose 4 x 4 ordered-dither threshold lies at or above the share
(`wheel_blur.z`), so the node keeps its depth, blend and draw order and needs no other pipeline.
`DrawItem::light_scale` (road shade) scales every light, fills included.
Light sources per scene:

| Scene | Lights |
|---|---|
| race (day) | cars: Env0 car lights 0..3 enabled by Env0 +0x10 bits 0..3 (`race::SunParams::day_car_lights`): light 0 = sun, the others fills (often a negative-diffuse light from below); ambient = global ambient + the enabled lights' ambients; world space |
| race course | the course items' `ItemLights`: Env0 scene lights 0..3 enabled by +0x10 bits 11..14 (`race::SunParams::course_lights`), global ambient 0; slots for the enabled lights with a non-zero diffuse or specular, ambient = the enabled lights' ambients |
| race (point-light courses) | per car `ItemLights` (up to 4 nearby lamps as directional lights) |
| showroom | `menu/showroom_<kind>.fbi`: global ambient + 3 lights in eye space |
| prize scenes | the `.prm` lights in scene space (turned by the view), global ambient 0 |

On dry daytime courses, Full lighting uses the road's direct-sun attribute A
([GTRW](../formats/course.md)) for the extra sun highlight in `cinema_lighting.frag`,
with or without ray tracing. The track colours already contain scenery shadows.
Applying the mask only to this highlight avoids darkening those colours twice.
At course load, `race::road_sun_map` samples the shaded triangles at one metre
per texel. The RGBA8 map is limited to 128 MiB and 8192 texels per side
on desktop and mobile. GT4 and Tourist Trophy can increase the spacing to fit
longer circuits within these limits.
Where roads overlap, it keeps the lower shaded surface and the shader
checks the visible surface's height to keep the shade off the bridge above.
Missing data, point-light courses (A holds a lamp index) and maps beyond the
size or work limits keep the unmasked highlight.

Textures are uploaded as RGBA8 with a full mip chain built on the CPU (2×2
box filter; SDL's Vulkan mipmap blits go zero-sized on non-square textures,
which loses the device on Mali GPUs) and linear/trilinear filtering with
`[video] anisotropy` (default 4×; Settings → Display → Anisotropic filtering
recreates the samplers). Models share textures with identical texels
(`GpuContext::acquire_texture`; a Mali driver spends ~185 KB on each texture
object); a CLUT-animated texture
becomes its model's own before its first update. Each `Uploader` batch goes
through one transfer buffer. A `GpuModel`'s per-frame updates
(`update_vertices`, `update_geometry`) go through a transfer buffer the model
keeps (mapped with cycling). In a race those of a frame, and its animated
textures', are recorded in one command buffer submitted ahead of the next
drawing (`GpuContext::gather_uploads`; not on OpenGL ES or for a headset),
else in one each;
`update_geometry` skips the index buffer when its contents did not change, and
given the meshes that changed (`MeshUpdate`) assembles only those.

Pipelines (one per `PipelineKey`: blend, cull, depth write, alpha write, coverage, lines) are
created on first use and cached in `GpuContext`. SDL 3.4's Vulkan backend has no pipeline
cache, and a pipeline takes ~65 ms to create on a Galaxy A15 (Mali), a stutter the first time a
combination appears mid-race (~200 ms on a Moto G Power 2024, Imagination BXM). Desktop drivers
are as slow without their own shader cache (the first runs after an update or a driver install:
50-190 ms per pipeline on an RTX 3080, a 190 ms stall at a race's GO). So everywhere
`GpuContext::warm_pipelines` creates the combinations races and menus use on a background thread
at start-up: the races' passes first, with the shaders of rare passes and the smaller targets
(off-screen particles, the reflection cube), then the transparent pictures (car models on the race's
gap pop-ups and results bar, the pickers' cars).
The list is `render/warm_keys.*`. It names each pass once (blend, cull, depth and alpha writes,
stencil, target), and `add_draw_variants` adds every way View3D can draw that pass, which changes
with the camera and the settings: clipped at the guard band, as a coplanar overlay, with or without
the alpha test, on the plain or a fast path, its cut-outs smoothed with MSAA. A new way to draw goes
there, and a new pass in the list. It is about 1,200 pipelines without MSAA and 1,600 with it, and about 1,900 and
2,400 with the stencil (the cars' reflections per pixel).
`canonical_key` folds the keys whose pipelines are equal on the device. A combination the list lacks
is created on first use. After the list finishes, each new key gives a warning with its packed value
and counts toward `GpuContext::warm_misses()`. A draw that gets ahead of an unfinished list after
Skip still logs "3D pipeline built on first use" but does not count as a miss.

The "Building shaders" page (`app/shader_wait.*`) holds the game as it opens while the list
is built: a bar, the count, and Skip (Cross, Circle, Triangle, Start or a tap), which opens the game
with the rest built behind it. The first 0.4 s stay black so a cached build can finish without
flashing the page. By default the game waits for the whole list, including on a later rebuild
after an MSAA change. The optional rendering passes, including requested ray tracing, count
as one job until their build finishes, including on failure. Only callers that explicitly choose
`ShaderWait::Policy::AllowBackground` let a build with under 5 s left finish behind the menus.
The wait applies with a disc open, outside the device test, benchmarks and scripted runs.
OpenGL ES builds nothing ahead.
`GT3R_SHADER_WAIT=<ms>` (testing) makes each pipeline
take at least that long and shows the page in scripted runs too.

On Android the compiling thread is named after the key while the driver works ("pipe" + blend,
cull, depth write, lines, coverage, alpha, "x" MSAA, e.g. `pipe100000x4`), so a crash report
names the pipeline, and the start-up log line "3D renderer: GPU …, driver …" gives the device
name and driver version.

On Metal the shaders reach the driver as source text, and the first start after an install compiles each of the model
shaders (up to 0.8 s apiece on an M1 Max) before anything can be drawn. `GpuContext::init` makes them, and the warm-up its
list, through `build_each`: on one thread as long as the driver has them kept, as on a later start. On a Mac the first
that takes 1 ms or more, which it has to compile (on a very busy Mac a kept one can take that long too), moves the rest to
several threads, half the cores, 6 at most (`gpu_build_threads`). The threads take the list's keys in its order, and stop
after the one each is on. One that fails there is made once more alone, and only that failure counts. SDL's Metal backend
keeps nothing between two of these calls and `MTLDevice` takes them from any thread. iPhone, iPad and the other drivers get
one thread: OpenGL ES's objects belong to its context's thread, and SDL's documentation does not promise it for Vulkan.

A Mali-G52 driver (r25p1, Android 11: Moto G20, realme C21Y) crashed in its shader compiler
(a null read in `cmpbe_v2_compile_multiple_shaders`) on the first pipeline it built, on any
thread, at any MSAA level. Tried one by one on a Moto G20 (Firebase Test Lab, see
[Platforms](PLATFORMS.md)): the crash needs `noperspective` varyings whose values the vertex
shader computes (the lit colour and fog). The same shaders without the qualifier, constant
`noperspective` outputs and the 0.2.0 shaders all compiled; optimised or inlined SPIR-V, no
`discard`, no grade pass and 1x MSAA still crashed. The model shaders now make those values
screen-linear by hand (above), and the background warm-up builds all 72 pipelines there.

There are eight samplers: the `clamp_u`/`clamp_v` combinations (otherwise repeat), each with
mipmaps or without (`scene::Texture::no_mips`: the full-size image only, no anisotropy; the
tyres, and the car bodies, whose textures all have TEX1 MXL 0).
`texture = -1` binds a 1×1 white texture.

Out-of-range indices are dropped on upload. A primitive's `index_count` is
rounded down to whole triangles.

Wireframe draws a per-mesh line list of unique edges, built on upload. It
uses a slightly depth-biased projection, so it works without
`fillModeNonSolid` (often missing on Android Vulkan drivers).

## Large scenes

`DrawOptions` options used by the race scene (all off by default):

| Option | Effect |
|---|---|
| `frustum_cull` | skip meshes whose bounding sphere (`GpuModel::MeshInfo::center/radius`, computed on upload) is outside the frustum |
| `draw_distance` | skip meshes further than this; `DrawItem::draw_distance` overrides per item (0 = never) |
| `far_clip` | GT3's far plane (eye depth): what lies beyond is not drawn (see "GT3 lighting" above) |
| `sort_blended` | blended primitives drawn back to front by mesh distance instead of model order |
| `fog`, `fog_color/start/end/max` | linear distance fog (not on background or helper items); `fog_gt3`: GT3's per-vertex depth fog (see "GT3 lighting") |
| `blend_alpha_ref` | alpha-test threshold for blended `kAlphaTest` primitives |
| `post_grade`; `snapshot`, `dissolve`, `trail` | full-screen passes over the finished picture, as GT3's before its 2D layer: the colour grade (levels, a curve per channel, saturation, in GT3's 8-bit table arithmetic; `post_grade_pixel` is the same on the CPU) and, in replays, a dissolve from a frozen picture and a trail of the last one |
| `dof` | GT3's replay depth of field, before those passes: the scene pass keeps its depth; five small single-sample pictures (`PipelineKey::single`, model.frag's `RESAMPLE` variant) downsampled from the picture, then a pass over the (multisampled) target draws the layers of `dof_layers` as quads at their depth, tested GEQUAL against the scene's depth. The OpenGL ES backend keeps the depth between the passes (a stored depth is not invalidated) |
| `haze`; `overlay`; `vignette` | `render::ScreenBatch` triangles in their own rectangle's units, in GT3's order after the scene and `dof` ([RACE](RACE.md#passes-after-the-3d-picture)): `haze` samples a copy of the picture (the scene pass, or the depth of field's last pass, then stores its picture and depth, and a second pass draws the haze, the `DrawItem::late` items and the overlay; depth-of-field frames get that pass too), `overlay` is added before the grade (sun glare, lamp glows), `vignette` is blended over the graded picture before the dissolve and the trail. Uploaded once per draw (one vertex and index buffer); the model shader's unlit and post modes, no shader of their own |
| `DrawItem::late` | drawn after every other item of the pass, with the scene's depth (the tyre smoke) |
| `DrawItem::spin_turn` | a modelled rim's spin blur (showroom wheels): the item is drawn as n instances turned about its own x axis by k / n of the turn (the `SPIN_COPIES` shaders). Each copy writes only its share of each pixel's samples (`gl_SampleMask`), so the resolve averages the copies a pixel holds and each copy's own depth keeps the brake parts behind its spokes sharp; past the sample count the copies take cells of a 4 x 4 ordered pixel pattern (`spin_copy_at`), and after the scene `spin_resolve` filters each rim's place on screen with a kernel weighing every cell alike (two or four bilinear taps a pixel apart each way: a 3 x 3 tent or 1 2 2 2 1), at the weight of how far apart a pixel's copies lie, for the mean of all of them. The filter reads and changes only the rim's own pixels: a mask pass draws a shape across each spinning rim on every sample over the scene's depth (`DrawItem::spin_mask_shape`, `Items::SpinMask`, `PipelineKey::spin_mask`, kept depth), so the body, a car in front or the tyre around the rim stay sharp (public issue 350: a hidden wheel's rectangle blurred the bodywork over it). The shape (`race::spin_mask_shape`, built per wheel and face when the race loads: `CarVisual::spin_masks_`, 144 triangles) is a flat disc with the rim's radius (`race::rim_disc`, measured from the menus' rim) 5 mm beyond the rim's face towards the eye, and a sidewall from the disc's edge to the tyre's inner ring on that side (`race::tyre_inner_ring`: the lit sidewall's inner edge, not the black disc closing the tyre's inner side), so a rim seen from the side, its lip beyond the disc's outline at the nearer edge, is covered to the tyre. It is drawn in the wheel's steered and cambered frame (not spun), so its outline on screen is the rim's, and the mask costs a few triangles a wheel, not every copy again; the brake parts seen through the spokes are filtered with them. n doubles from the sample count while the copies would lie more than 1.5 pixels apart at the rim's edge, up to 64 and 16 cells and no more than fit 1.5 pixels apart over a radian of the edge (`spin_copy_count`). `DrawOptions::spin_copy_gap` widens those 1.5 pixels: at 3 (races on phones and tablets), half the copies at every size, down to the sample count; `DrawItem::spin_copy_gap` sets an item's own, `spin_copy_least` and `spin_copy_most` the fewest and the most it is drawn as. OpenGL ES 3.0: a copy a pixel. Views without the filter (VR, offscreen, the reflection cube): a copy a sample |

`DrawItem::background` draws an item first, without depth writes, culling or
fog (sky domes; pass `translate(eye)` as the transform). `DrawItem::in_order`
draws an item whole at its place in the list, as the PS2 sends a model: its
opaque meshes, then its blended ones in model order, before the opaque meshes of
later items and outside the `sort_blended` pass (the race's course scenery,
wet-road frame passes and car shadows, so passes without depth writes stay
under the cars drawn after them). `DrawItem::in_order_join` makes an in-order item part
of the in-order item before it (its opaque meshes after that item's opaque ones, its blended
ones after that item's blended ones): the course's moving nodes, a model of their own, keep
their opaque passes under the scenery's translucent ones (fences, light shafts).
`DrawItem::model_order` draws every pass of an item in model order, opaque and blended
interleaved, at its place in the list and outside the blended phase, as the PS2 runs a car's
program: an opaque part drawn after a decal that wrote no depth covers it, and the glass leaves
its depth before the parts behind it (the cabin) are drawn. The items behind such an item come
before it in the list (cars far to near): its glass hides what is drawn after it. Fading items
(`alpha` < 1) are drawn as without it. Drawn far to near, such items shade what the nearer ones
then cover: with `DrawItem::depth_prepass` their opaque passes first write their depth alone,
the nearest item first, through `no_color.frag` (`PipelineKey::prepass`, pushed a little away
from the eye so that the item's own passes at that depth pass over it), before the first
`model_order` item, or with `DrawOptions::prepass_first` at the start of the opaque items
(after the last `depth_reset` one), so what they hide of the course is not shaded either. Not
their blended, alpha-tested, depth-only, coplanar or glass passes, nor an item that fades,
spins or blurs, nor one that GT3's guard band or far plane would cut (model.frag drops those
fragments, `no_color.frag` would write their depth). Six cars together under a long lens on an
Adreno 650: 49-50 fps without it, 56-57 with it. `View3D::stats()`
returns meshes drawn/culled, draw calls and triangles of the last draw.

On Metal, rounding vertex positions differently in the depth and color passes can leave
black gaps on cars. Depth bias cannot fix a pixel only the pre-pass covers. The Metal
variants of `model.vert` mark `gl_Position` as invariant (MSL 2.1). The bundled SDL also
sets [`preserveInvariance`](https://developer.apple.com/documentation/metal/mtlcompileoptions/preserveinvariance)
so the Metal compiler guarantees matching positions across passes.

`View3D::encode` sets the pipeline, buffers, textures and uniforms only when they differ from
what the pass has, and a primitive whose indices continue the previous one's in the same mesh,
with nothing changed in between, joins its draw: the same triangles in the same order, so the
picture is the same (Metal and Vulkan byte for byte; ANGLE can differ by 1/255 on a few edge
pixels, less than its own run-to-run differences). GT3's packets hold 20-30 triangles each: on
a 6-car Trial Mountain race this cut the draws by about a third (1,668 to 1,106 a frame in the
main view) and the scene's CPU time by about a quarter.
`math3d.h` has `rotate_x`, `rotate_z` and `rotate_quat`.

## Automatic car detail

`[video] car_detail = high` (ours; `render::CarDetail`, shared by both games). `render::DetailBudget` finds by trying how many triangles the race view's picture may have at
the dynamic resolution's target (60 frames a second, or the whole number of display refreshes next to it); `render::DetailPlan`
shares what that leaves over the game's own detail among the cars: first LOD 0 models, the largest on screen first, then more
copies for turning showroom rims (`DrawItem::spin_turn`).

- The cars start at the game's LODs, their turning rims at the fewest copies (4 on a car the game draws at LOD 0, one a sample
  beyond), and never get more than 32 (16 on another car than the view's own). Each second without a missed
  frame adds some triangles while a car could use them; missed frames take them away, and that many are not tried again for 15 s
  (30 s, then up to 2 minutes after more; 15 s again in the next race and after a minute without a miss).
- The view's own car (the player's, or a replay's followed car) counts as twice its size when the room is shared out, as GT3's
  rule keeps its LODs twice as far (docs/specs/presentation.md §U), on every device. Another car's rims get at most half the copies the own car's
  would at that size (3 pixels between them at the edge, not 1.5), and are a step behind them while there is room for fewer.
- The pixels a turning rim's copies paint count too, 32 as a triangle, so a wheel close to the camera gets fewer copies in the
  same picture. Frames that miss one after the other (two within a quarter of a second) halve the added detail at once; it comes
  back by steps after a second.
- With dynamic resolution the added detail goes first when frames are slow, and the resolution rises once the cars need no more
  or can have no more (`DetailBudget::for_resolution`). A second judged second still too slow after a cut takes all the added
  detail away (not tried again for the same 15 s, doubling), so the resolution judges the frames: the cuts alone would keep a
  little detail that costs next to nothing and hold the resolution behind it.
  A race too slow at the game's own detail ends the quick growth of its first seconds at once (each of its seconds held the
  resolution back, with no room to grow into).
- The one-player race view only (`RaceScreen::plan_detail`). The mirror, a split screen, a headset, Super Sampled PS2, scripted
  runs and the race behind a menu keep the game's LODs. Photo mode and the video export draw every car at LOD 0 on any device
  and setting.

## Thermal control

GT3, GT4 and TT use the engine's `render::ThermalGovernor` on Android phones and tablets.
`render/thermal_targets.h` sets the ceiling for Unlimited to the fastest advertised mode at the
current resolution. This also applies with VSync off. The game requests that mode again after cooling.
Turning thermal control off removes the ceiling while keeping the refresh request.

Android's thermal status and forecast come from `platform::ThermalMonitor`. Race and replay frame
times can lower the rate further only while the phone is warm or hot. Automatic stops at 60 fps
and leaves fixed 30 and 60 fps targets alone.

GT3 judges the wall time of each race or replay frame at the start of the next iteration. Pauses, menu backdrops,
previews and photo mode do not count. Film replays fill a deliberate 30 fps slot with several renders and video
export draws without pacing. Both suspend the governor until ordinary playback resumes. Screenshots, windowless
runs, `--benchmark` and the Settings benchmark run without it. Use `--visible` with `GT3R_RACE` to test it.

Android can delay or decline a request to change refresh rate. On a slower step the game uses the
actual refresh to pace frames, with a floor of 60 fps even when a whole number of refreshes per frame
would put it below that. Give `DynamicScale` and `DetailBudget` the same refresh and frame limit through
`set_refresh` so they keep their settings across the switch and count only genuine misses.

On Android phones and tablets, check the three-second `Race perf` lines alongside `Thermal:` step changes.
`present` measures time the CPU spends presenting frames. `GPU fence` gives the mean completion time in ms
and the sample count in parentheses. Display pacing can contribute to both. Once a second the game samples four
consecutive frames using the device test’s fence thread. The first establishes a baseline. A gap in the results
starts a new baseline. OpenGL ES has no fence samples.

The same line includes Android’s thermal status even with thermal control off. Automatic mode also includes the
governor’s latest forecast headroom when available. CPU and GPU MHz are snapshots taken near the start of the
interval, for the core running the game thread and the graphics device. Android often restricts access to
these clocks. Missing measurements are omitted. Compare several intervals at the same resolution and scene
complexity before attributing a change to throttling.

## Device test

Settings → Display → **Performance benchmark** offers two runs of the same section of Route 5.

- **Find recommended settings** ignores previous selections for the settings it tunes in the test process. It starts with
  Automatic 3D resolution and dynamic resolution on, even if the player chose a fixed size or disabled dynamic resolution.
  The result sets Automatic anti-aliasing (`msaa`), `car_detail`, `car_reflections`, `lighting_shading` and `ray_tracing`
  where supported, plus the starting resolution and lower limit for Auto. Manual settings still win in the game.
- **Test current settings** (`--device-test-current` in the copy) takes the effective settings, including any Automatic
  choices, the current resolution policy and the previous race's starting point if applicable. It skips the search and
  measures only that mix, even below 60 fps. It waits for requested ray tracing to draw before measuring. It cannot
  change a recommendation, edit the player's settings or mark a setting unsafe.
- **Apply recommended settings** clears the manual keys named by the recommendation, including the older
  `full_car_detail` alias, sets 3D resolution to Auto and enables dynamic resolution. Unrelated options such as the car
  reflection method stay as they were. The row is disabled during a run, without a calibrated recommendation for this
  GPU and driver, and when the player has no overrides to replace.

The engine (`render/device_test.h`, `render/device_test_run.h`, `platform/device_test_process.h`) owns the search,
timing, result file and process. The scene and settings live in `app/device_test.cpp` and `app/device_test_plan.h`.

- **Its own process.** The game starts a copy of itself with `--device-test <file>` (desktop: this program again,
  `--visible --pace off --device-test-size <the game's window in pixels> --device-test-at <its place>`, or `--headless`
  when the game has no window; Android: `DeviceTestActivity`, declared with `android:process=":devicetest"`, through
  `GT3Activity.startDeviceTest`). The copy opens the disc, loads the scene, measures, writes
  a pending file and exits. Only a completed run of the requested kind replaces the previous result by rename.
  Recommendations use `<user data>/device_test.ini` and measurements use `device_test_current.ini`. The copy keeps
  its own log (`gt3r-device-test.log`) and never saves `config.ini`.
  Its window (a phone's screen; on a computer a window over the game's, without vsync) shows the scene as it is
  measured. Its frames overlap as the game's do, the CPU working on the next while the GPU draws the ones before, so a
  GPU that raises its clocks under a steady load does so here too (`GpuContext::time_frames`): an empty command buffer
  with a fence follows each presented frame, a thread notes when each fence signals, and a frame's GPU time runs from
  when the GPU could start it (the frame before's fence, or the frame's first submission, `GpuContext::note_submit`, when
  the GPU was idle by then) to its own fence. Its CPU time is its work, less presenting. The GPU's times arrive a frame or
  two after the CPU's; the runner pairs them by frame (`GpuContext::frame_serial`) and drops a step's frames still in
  flight from the step before. Without SDL_GPU's fences (OpenGL ES), and with `GT3R_DEVICE_TEST_WAIT=1` for
  comparisons, each frame waits for the GPU (reading a pixel back) before it is shown instead. Without vsync, no display
  cap hides costs under 16.7 ms. On an M1 Max both ways give the same frame (GT3's scene with ray tracing Full: 8.9 and
  9.8 ms average over 120 frames). The player's input never reaches its race; Esc, Back, closing
  its window or, on a phone, switching to another app stops it, which the file records as `stopped` with no values blamed
  (Settings then shows Stopped). A recommendation run that ends without a result (a driver crash,
  a lost GPU) or names no new step for 20 s (a hang: the game ends it) has the values of the step it was on written to the
  file's `[unsafe]` section; they are never used on that GPU again, and the test starts again without them (twice at most).
  iOS has no second process: there the button is not offered yet.
- **The scene** is one section of a race, moving: the race runs on from `warp=` (`GT3R_RACE ... section=1`), 2 s of lead-in
  (`Runner::kLeadSteps`) and then the 5 s measured (`kSectionSteps`), at the race's own speed. The computer drives every car and
  the race is the same every time, so the section is too. At the lead-in's end the race screen keeps the race and the picture as
  they are (`RaceScreen::note_section_step`: `exact_live_snapshot`, the screen's own state as a replay's keyframes keep it, the
  smoke, the course's animations, the camera); at the section's end they are put back (`back_to_section_start`) and it plays
  again, as often as the test needs: the one cut the player sees. Nothing is loaded or built at it. GT3's section: Route 5 at
  night with six cars and spray, 11 to 16 s into the race in the chase view (`event=ANST0001`), on the heaviest course
  measured on an M1 Max and the heaviest part of its race's first 50 s; at fixed settings (3840x2160) its half seconds stay within
  5% of their average. The touch controls are not shown (`TouchLayout::None`).
- **Ray tracing** (where the optional passes run: Vulkan, Metal; `GT3R_DEVICE_TEST_RT=0` leaves it out). The best mix has
  the default lighting and no ray tracing. When it holds the target, Full lighting
  with each ray tracing tier is tried there (`Plan::trials`), Full first, then Standard and Shadows only; the first whose
  frame holds the same target is kept and its `lighting_shading` and `ray_tracing` join the result. None holding, or the
  best mix missing the target, the result has the default lighting and ray tracing off. The copy's race loads its models with the triangles to
  trace (`App::device_test_ray_tracing`, `GpuContext::set_ray_tracing`), their trees built on a worker as it loads, and
  builds the passes' pipelines from the start. A trial's frames count from the first that traced
  (`GpuContext::ray_traced_frames`: its pipelines and trees ready), up to 8 s later; a trial never drawn is not measured
  (`Search::not_drawn`). The log names each trial's traced frames, and each final pass's ("drawn in 443 of 443 frames").
- **Live changes.** In the lead-in the ordinary settings are drawn for 3 frames each, building their pipelines (with
  `GpuContext::keep_msaa_pipelines`, each MSAA level keeps its pipelines aside while another is in use); then at least 0.3 s of
  frames bring the GPU's clocks up. From there the settings change live (`Screen::video_settings_changed`) between short blocks of
  frames. A change costs its first frame (a new MSAA level's targets: 34 ms of CPU on a Galaxy A15), which is dropped. A block that is
  compared with its neighbors keeps 5 frames (at least 80 ms); one judged against the target drops 4 and keeps 20 (at least 0.4 s).
  A block is the mean of its frames' middle three fifths, the CPU's with one race step a frame, as at 60 frames a second. While
  a lever is judged the next block starts as soon as the last one's frames are sent, without waiting for the GPU to finish them
  (`Search::ahead`). An MSAA level the GPU does not offer is not tried (`device_test::keep_offered`: Mali has no 2x, which
  `GpuContext::set_msaa` draws as 4x).
- **The search** (`device_test::Search`) starts at the platform default (`platform::auto_render_scale`, 100% on a
  computer or up to 900 lines on a phone). A frame costs max(CPU, GPU) plus 0.5 ms for presentation. The search aims
  for 13 ms to leave a margin for a warm device. If the best mix holds that target it tries ray tracing where supported.
  Otherwise it tries 2x MSAA, High car detail and MSAA off, giving CPU-saving settings priority if the CPU alone misses
  the target. Each comparison holds resolution fixed and alternates blocks with a setting and without it. The two
  neighboring blocks give the baseline for the one between them as the scene changes. A saving of 3% on the GPU
  (or the CPU for a CPU-saving setting) counts. The decision margin starts at 6% and narrows with the square root of
  the number of comparisons, up to 12. A block cut short by the end of the section is repeated.
- **The final passes** (`device_test::Passes`) play the section at the chosen settings. Recommendations run dynamic
  resolution. A measurement follows the player's dynamic resolution setting. At a fixed scale the passes start
  immediately. With dynamic resolution they begin once the scale has stayed put for 2.2 s (10 s at most), even at
  the floor, since a one-second probe can reach it temporarily. The section is then played until two passes in a row
  agree, within 4% (or 0.2 ms) on the average frame
  and 10% (or 1 ms) on the 99th percentile: two passes on a steady device. After six that never agree the last two are
  reported and the results page says the frame rate kept varying (`varied`). The result is the two passes together, or the
  last alone when it is the slower by over 1% (a device getting warm). The settings hold when the average frame is within 1/60 s
  and at most a tenth of the frames are over it by more than a tenth. When they do not, the next lower ray tracing tier or the next
  ordinary setting is tried and the passes begin again. The copy shows its frames without vsync, so its dynamic
  resolution is given each frame's time plus a tenth (`Runner::kNoVsyncShare`) to account for missed refreshes.
- **Protecting car reflections.** Once the ordinary settings are exhausted, dynamic resolution may go down to 35%
  (`low_floor`, `platform::kMinRenderScale`) instead of 50%. Only if the full passes still miss the target does the search
  compare car reflections on and off at the same settled scale. This last resort must save 3% of the whole frame,
  measured over at least five comparisons so the fastest and slowest can be discarded. Saving work on the faster
  processor alone cannot qualify. If the mix
  does not change, the original passes stand. If it changes, full passes must also reach 60 fps or confirm the saving.
  Otherwise the previous picture and its measured frame times are kept. The result records `misses_60` if necessary.
- **The starting scale.** A recommendation records the average 3D scale of the reported passes, the window's pixel
  dimensions, the mode, and whether dynamic resolution was on. Auto starts at that pixel count, clamped to its floor and
  ceiling if the screen size changes. Later races resume at `dynamic_start`, which a new recommendation clears. With a
  calibrated result, the first race frame restores that starting size so time spent in menus cannot raise it. A fixed
  resolution always wins. Older files still supply automatic graphics choices and any lower floor, but a scale measured
  without calibration cannot set the starting size. The page labels these runs and prompts the player to retest.
- **Checks.** `GT3R_DEVICE_TEST=1` starts the test with the game. In the copy's environment: `GT3R_DEVICE_TEST_TARGET=<ms>` aims for another frame
  time (a fast computer then goes through the whole search), `GT3R_DEVICE_TEST_DYNAMIC=0` keeps the final passes at the search's
  resolution, and `GT3R_RACE` with `section=1` measures another race. Each pass's log line has its average frame by half
  seconds: with a target of 1000 and no ray tracing, how heavy and how even a section is. On an M1 Max (1920x1080) the copy takes 14 s with two
  final passes of 5 s, 19 s with three.
- **What the player sees.** The race runs silently, with a cut each time the section starts over. The benchmark page
  compares the recommendation and last test side by side, including frame rate, screen size, measured scale, dynamic
  resolution and graphics settings. Details below include the target, stability, number of passes, mean and 99th
  percentile frame times, CPU and GPU times, and any quality and ray tracing trials (`device_test::measured_rows`).
  The game's `Performance benchmark` log entry names the mode and distinguishes manual choices from recommendations.

## API summary

| Header | What |
|---|---|
| `render/gpu_context.h` | `GpuContext` (device, 2D renderer, pipelines, samplers), `Uploader` |
| `render/gpu_model.h` | `GpuModel` (upload of a `scene::Model`; `update_vertices`, `update_textures`, `update_geometry` for per-frame changes: billboards, palette animations, moving course nodes, the cars' mud flaps and steering parts), `model_stats()` |
| `render/view3d.h` | `View3D::draw(renderer, rect, camera, items, options)`, `draw_to` (straight into a texture: VR eyes), `DrawOptions`, `WireMode` |
| `render/camera.h` | `OrbitCamera` (pad, mouse, touch, turntable) |
| `render/math3d.h` | `Vec3`, `Mat4` (column-major), `perspective`, `frustum` (off-centre, VR eyes), `Frustum` (screen placement for any field of view), `look_at`, `inverse` |
| `render/test_models.h` | procedural test scenes, ground grid |
| `app/screen_model_viewer.h` | `make_model_viewer(title, items, loader)` |

Coordinate conventions:

- Right-handed, +Y up.
- Clip depth 0..1, reversed: 1 at the near plane, 0 at the far plane (`perspective`,
  `frustum`). Every pipeline tests GREATER_OR_EQUAL, with or without depth writes, against
  a clear of 0. This is GT3's Z buffer (24-bit, its maximum at the near plane, every pass
  tested GEQUAL), so second passes over the same vertices pass on equal depth. In a float
  depth buffer it also keeps the precision at any distance: decals a few millimetres above
  a car body stay in front in the replay cameras' telephoto shots (100-150 m, a field of
  view down to 1.4 degrees), where the usual 0..1 mapping resolved only about 1 cm and they
  flickered against the body.
- That precision also separates course faces GT3's Z buffer merges: a face drawn over an
  earlier one from other vertices, on its plane to within millimetres (Midfield's grandstand
  windows: the frames lie 0.1 mm from their glass, issue 349). GT3's 24-bit Z gives both the
  same depth and GEQUAL lets the later face win; ours sees sub-millimetre differences that
  change with the camera, and the two fight. `gtm1::mark_coplanar_overlays`
  (`formats/model/coplanar_overlays.h`, run on every course GTM1 mesh as it loads) marks
  such later primitives `scene::kCoplanarOverlay`: same facing, every corner within 5 mm of
  an earlier depth-writing triangle's plane of the same mesh, overlapping it (not just along
  an edge); passes over a marked primitive's vertices are marked too. Those draw with
  `PipelineKey::depth_bias`: 64 units of a float depth buffer (2^-23 of the depth each,
  about 0.5 mm at 60 m, under GT3's Z step there) plus a slope factor of 1/16. A larger
  slope factor lifts the face by a share of a pixel's depth change, centimetres of road at a
  grazing angle in a small or low-resolution view: at 1 the road hid the start line painted
  1 cm above it in A-4's preview box (issue 429), and faces other models draw over it later. Marking
  compares a triangle only with those whose normals have about the same x, and takes 6-60 ms per
  course on the development Mac (Seattle the most). A mesh whose faces all look one way gains nothing
  from that: 180,000 triangles in one flat mesh take 0.4 s.
- `scene::Mesh::transform` is column-major and applied as
  `item.transform * mesh.transform`.
- `Model::compute_bounds` ignores mesh transforms. Decoders with
  transformed meshes should fill `bounds_*` themselves.

## Model viewer

`make_model_viewer(title, items, load)` shows a list and a 3D view. The
highlighted item loads after 0.25 s (or on Cross). If `load` throws, the
error message is shown.

Controls:

- List: Up/Down select, Cross enlarges the view, Square cycles wireframe
  (solid / solid+wire / wire), L1/R1 zoom, Triangle goes back.
- Enlarged view: stick/d-pad orbit, L1/R1 (or L2/R2, right stick) zoom,
  Cross toggles the turntable, Select cycles LOD (0..n, all), Start cycles
  cull override (material/none/back/front), L3 toggles the grid,
  Triangle/Circle return to the list.
- Mouse: left-drag orbits, right/middle-drag pans, wheel zooms.
- Touch: drag orbits, pinch zooms, tap a list item to load it (tap again to
  enlarge).

For screenshots, the `GT3R_VIEWER` environment variable presets state:

```bash
GT3R_VIEWER="item=1,full=1,wire=1,lod=-1,cull=0,spin=0,yaw=0.5,pitch=0.3,zoom=0.8,grid=1" \
  gt3r --screen viewer --shot out.png
```

The demo screen `viewer` ("3D viewer (test scene)") needs no game data, so
`--screen viewer` also works before a disc is chosen.
