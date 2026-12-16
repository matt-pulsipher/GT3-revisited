# NVIDIA DLSS

`GT3R_DLSS` builds (Windows, Vulkan; off by default) can rebuild the 3D picture with NVIDIA DLSS Super
Resolution, or anti-alias it with DLAA, in the place of the renderer's own temporal anti-aliasing and
upscaling (`cinema_taa.frag`, `CinemaPass::encode_upscale`), on NVIDIA RTX graphics cards. Every other
build, and a `GT3R_DLSS` build whose player keeps the built-in upscaler, draws the same picture as
before, bit for bit (see [Checks](#checks)).

DLSS goes through NVIDIA Streamline (MIT), which loads NVIDIA's `nvngx_dlss.dll`. GT4 Revisited also has NVIDIA
DLSS Frame Generation (DLSS 3) with NVIDIA Reflex ([Frame generation](#frame-generation)).

## Settings

| `config.ini [video]` | Default | Effect |
|---|---|---|
| `upscaler` | `temporal` | `temporal`: the game's own temporal anti-aliasing and upscaling. `dlss`: NVIDIA DLSS in their place where it can run (otherwise the game's own). `dlaa`: DLSS at the picture's own size, whatever `upscaling` says. |
| `frame_generation` | `off` | `on`: NVIDIA frame generation in races (GT4 Revisited), with the Upscaler at NVIDIA DLSS, on a GeForce RTX 40 series card or later (RTX Ada and later). |
| `upscaling` | `off` | The size the scene is drawn at, for both upscalers: `quality` (two thirds of the width and height), `balanced` (58%), `performance` (half), `ultra_performance` (a third; DLSS only, the built-in upscaler takes it as `performance`). With DLSS, `off` is DLAA. |

Both need `lighting_shading = full`. DLSS runs whether `temporal_aa` is on or off (it is the
anti-aliasing). The Display settings of both games have an **Upscaler** row (Built-in, NVIDIA DLSS) and
the **Upscaling** row; Upscaler is greyed, with the reason, where DLSS cannot run: another build, no
NVIDIA RTX card, an old driver, or Streamline's or NVIDIA's DLLs missing beside the game.

## Building

    cmake -DGT3R_DLSS=ON ...

- SDL is then built from source (`GT3R_FETCH_SDL`) with `cmake/patches/sdl-gt3r-vulkan-interop.patch`
  (below).
- The NVIDIA Streamline SDK (v2.14.16, its release zip, 276 MB, checked by its SHA-256) is fetched at
  configure time; `FETCHCONTENT_SOURCE_DIR_STREAMLINE` points at one already unpacked (its `bin/x64`,
  `include` and `license.txt`). On the development machine it is kept outside the repository, in
  `C:/projets/gt4-revisited/cache/streamline/sdk` (the zip beside it; `cache/` is in the repository's
  `.git/info/exclude`).
- After the build, `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `nvngx_dlss.dll` (DLSS
  310.9.16), and for frame generation `sl.dlss_g.dll`, `nvngx_dlssg.dll`, `sl.reflex.dll`, `sl.pcl.dll`,
  `NvLowLatencyVk.dll`, with `nvngx_dlss.license.txt`, `reflex.license.txt` and `streamline.license.txt`,
  are copied next to the game. None of
  NVIDIA's files is kept in this repository; a package that ships DLSS carries them with their licenses.
- Only `src/render/dlss.cpp` sees Streamline's headers and `GT3R_DLSS` (a source property set in
  `cmake/Dependencies.cmake`); other builds compile its stubs, so turning the option on or off rebuilds
  that one file. The compiler is MinGW: Streamline's C API is loaded from the DLL at run time
  (`GetProcAddress`), no MSVC library is linked.

## How it runs

**Device.** Before the SDL_GPU device is made (`GpuContext::open_sdl_gpu`), `dlss::prepare_device`
loads `sl.interposer.dll` from the game's folder by its full path, starts Streamline with DLSS and checks
its requirements, then points `SDL_HINT_VULKAN_LIBRARY` at the interposer: SDL loads Vulkan through it.
Streamline's `vkGetInstanceProcAddr` hands out the driver's own functions but for the few it wraps: the
instance and device creation, where it adds DLSS's extensions and features (`VK_NVX_binary_import`,
`VK_NVX_image_view_handle`, `VK_KHR_push_descriptor`, buffer device address, timeline semaphores), and the
swapchain and presentation, which Streamline needs to see every frame. A device that cannot be made that
way is made again from the driver's own loader, and DLSS stays off. No updates are downloaded over the
air: the DLL beside the game is the one that runs.

**SDL patch** (`SDL_GT3R_*`, declared in `dlss.cpp`, not in SDL's headers): the `VkInstance`,
`VkPhysicalDevice`, `VkDevice` and queue behind an SDL_GPU device; the `VkCommandBuffer` behind an
SDL_GPU command buffer (outside any pass); and for a texture, `SDL_GT3R_BeginGPUVulkanTextureAccess`
moves it out of SDL's default layout (sampled: `SHADER_READ_ONLY_OPTIMAL`; written: `GENERAL`) with
SDL's own barrier and reports its image, view, memory, format, usage and layout, and
`SDL_GT3R_EndGPUVulkanTextureAccess` brings it back. SDL binds a pipeline and its descriptor sets anew in
every pass, so nothing needs restoring after DLSS's commands. `SDL_GT3R_GetGPUVulkanTexture` describes a texture
as it stands between passes, in its default layout, with no barrier (frame generation's inputs, read at
the presentation). SDL keeps the passes' state only in debug mode, so the functions check that no pass
is open only there: outside it the caller makes sure (an earlier version checked always and refused
command buffers whose pass flags were stale).

**Each frame**, `CinemaPass::encode` calls `encode_dlss` instead of `cinema_taa.frag` or
`encode_upscale`, with the scene drawn at `dlss::render_share` of the picture (`CinemaOptions::upscale`):

1. `cinema_dlss_mv.frag` writes the motion DLSS reads (RG16F): `aux_vm_`'s, and where nothing was drawn
   (the sky, which the G-buffer leaves at zero) the camera's own, so the sky turns with the view.
2. `dlss::evaluate` tags the lit HDR picture, the reversed-Z depth (`depth_src_`), the motion (scaled by
   −1: DLSS's points back to the last frame) and the output, sets the camera, the jitter in the scene's
   pixels and the camera cuts, and records DLSS into the frame's command buffer. DLSS's auto exposure is
   used (the game's exposure comes after).
3. The output (`dlss_out_`, the HDR format with storage) takes `cur_hdr`'s place; the passes after it
   (depth of field, motion blur, bloom, auto exposure, composite) run at the picture's size, as after the
   built-in upscaler.

The jitter is the upscaling's (Halton 2, 3 over 8 / share² places), up to 72 places for DLSS (Ultra
Performance), and the models' textures take the upscaling's mip bias (log2(share) − 1). The jitter's sign
was found by comparing all four: with the wrong ones, DLSS's picture is soft one frame and jagged the
next.

## Measurements

RTX 2000 Ada Generation, driver 621.14, Windows 11, Tsukuba (day), Tsukuba in the rain and Special Stage
Route 5 (night), 6 cars, chase view, Full lighting without ray tracing, `msaa = 1`, frame 400 of a
scripted race. The machine was shared with other builds: frame times are indicative.

The GPU's own time in DLSS (`GT3R_DLSS_TIMING=1`, mean of 240 frames), 4K output (1280×720 window,
`render_scale = 3.0`), Tsukuba:

| Mode | Scene size | NVIDIA's model (default) | Model E (`GT3R_DLSS_PRESET=E`) |
|---|---|---|---|
| DLAA | 3840×2160 | 6.2–7.8 ms | 3.3 ms |
| Quality | 2560×1440 | 5.8–6.0 ms | 3.0 ms |
| Performance | 1920×1080 | 8.5 ms | 3.0 ms |

Median frame interval at 4K (ms):

| | Native (built-in TAA) | DLAA | Built-in Quality | DLSS Quality | Built-in Performance | DLSS Performance |
|---|---|---|---|---|---|---|
| Route 5 (night) | 16.3 | 16.8 | 11.0 | 11.2 | 9.2 | 9.3 |
| Tsukuba | 12.3 | 18.6 | 9.3 | 13.8 | 7.9 | 15.7 |
| Tsukuba, rain | 13.1 | 13.5 | 10.7 | 10.4 | 8.6 | 8.4 |

On this entry-level card NVIDIA's transformer models cost 6 to 8.5 ms at 4K: where the GPU is the limit
(Tsukuba) DLSS is slower than the built-in upscaler at the same size; where the processor is (Route 5,
rain) the two cost the same. NVIDIA's older model E costs half as much, with a softer picture.

**Picture** (1280×720, so that every pixel is seen): DLSS Quality and Performance keep the cars' outlines
and the wing smooth and steady from frame to frame, where the built-in upscaler at the same sizes leaves
stair steps and some speckle in the tail lights; DLAA is as smooth as the built-in temporal
anti-aliasing at full size. The road, the grass and the signs in motion show no trail. In the rain a few
stair steps remain on the roof's outline in Quality.

## Frame generation

NVIDIA DLSS Frame Generation (DLSS 3, Streamline's `sl.dlss_g`) makes a picture between two of the game's
at their presentation, from the two pictures, the scene's depth and motion and the camera; NVIDIA Reflex
(`sl.reflex`, `sl.pcl`) keeps the latency down and must run with it. GT4 Revisited only, in races, with
the Upscaler at NVIDIA DLSS (DLSS's tags of the depth and motion serve both).

**The interface is not interpolated.** Streamline needs the picture without the interface (HUD-less)
and the interface alone. With `frame_generation = on`, `frame_gen::FramePass` (`src/render/frame_gen.h`)
has the 2D renderer draw the frame into a target of the window's size; View3D, as it draws the race's
picture, draws it again into a second target (`frame_gen::draw_scene`); at the frame's end
`shaders/frame_gen_ui.frag` writes the interface's mask: the frame, opaque, wherever it differs from the
picture without the interface, transparent elsewhere. The two go to Streamline as the HUD-less colour and
the UI colour and alpha, with the race picture's rectangle as the backbuffer's subrect; the frame is drawn
onto the window as it was (no pixel differs from a frame without the pass). Every element of the HUD,
the pause menu and the messages is therefore shown as the game drew it.

**Off outside the races.** A frame whose race picture DLSS has not made (menus, loading pages, replays'
own screens, a camera without the Full passes) turns frame generation off for its presentation, and
Reflex's low latency mode with it; Reflex's sleep and markers run every frame.

**Each frame** (`App::iterate`): `frame_gen::begin_frame()` (a Streamline frame token shared by DLSS, the
markers and the presentation; Reflex's sleep; simulation start), the simulation's end and the rendering's
start before the frame is drawn, the rendering's end and the presentation's start and end around
`SDL_RenderPresent`.

**Menu.** Settings > Display > **Frame generation** (Off, On (NVIDIA DLSS)), greyed with the reason
without a GeForce RTX 40 or later, without Windows' hardware-accelerated GPU scheduling, without Reflex's
files, or with the Upscaler not at NVIDIA DLSS.

**Checked** (RTX 2000 Ada, driver 621.14): Streamline reports frame generation supported and ready
(`DLSS: frame generation ready, DLSS-G 310.9.16`), turns it on in a race with status OK and no warning,
and Reflex measures 7.2 to 8.3 ms from the simulation's start to the end of the GPU's rendering (Tsukuba,
1280×720, DLSS Quality). The picture without the interface has none of the HUD and the mask has all of it
and nothing else (`GT3R_FRAME_GEN_SHOW`); the frames the game draws are unchanged.

**Not checked: the generated pictures.** Test runs here have no window on the screen (they must not
show one or take the focus). Presenting to a window placed off the displays (`GT4R_PRESENT_HIDDEN=1`),
Streamline presented one picture per frame: no generated picture reached that window, with no error
or warning. Whether frame generation doubles the pictures shown, and how they look, is to be seen on a
real display: `frame_generation = on`, then `GT3R_DLSS_STATS=1` logs the pictures shown and rendered a
second and Reflex's latency every two seconds.

Not done: turning the swapchain over when frame generation goes on or off (NVIDIA's advice, against the
copy it adds while off), multi-frame generation (RTX 50), and frame generation in GT3 Revisited.

## Diagnosis

| Environment variable | Effect |
|---|---|
| `GT3R_DLSS_LOG=1` | Streamline's verbose log in the game's log (the extensions it adds, its plugins, NGX). |
| `GT3R_DLSS_TIMING=1` | The GPU's time in DLSS (Vulkan timestamps around each evaluation), its mean logged every 240 frames. |
| `GT3R_DLSS_PRESET=<letter>` | One of DLSS's models for every mode (otherwise NVIDIA's choice), for comparisons. |
| `GT3R_DLSS_STATS=1` | Every two seconds: the pictures shown and rendered a second, whether frame generation ran, Reflex's latency. |
| `GT3R_FRAME_GEN_SHOW=ui` or `scene` | The interface's mask, or the picture without the interface, shown instead of the frame (frame generation's inputs). |
| `GT4R_PRESENT_HIDDEN=1` (GT4) | A run without a window presents anyway, to a window placed off every display that cannot be focused. |

The log always says what DLSS did: `DLSS: ready, DLSS 310.9.16 (Streamline 2.14.16)`,
`DLSS: mode 3, 2560x1440 -> 3840x2160`, or `DLSS: off, ...` with the reason.

## Checks

- A `GT3R_DLSS` build with the built-in upscaler, and a build without `GT3R_DLSS`, draw the same
  pictures as the version they come from (Tsukuba, frame 400, upscaling off and quality: no pixel
  differs).
- `upscaler = dlss` with the DLLs taken away: `DLSS: off, sl.interposer.dll missing`, and the picture is
  the built-in upscaler's, pixel for pixel.

## Known limits and next steps

- Streamline warns that it cannot hook `vkCmdBindPipeline`, `vkCmdBindDescriptorSets` and
  `vkBeginCommandBuffer` (command buffer state tracking, which the game does not need), and, once at the
  first evaluation, that it has not yet seen a presentation.
- Ray Reconstruction (`sl.dlss_d`, in the place of the ray tracing's denoisers) is not done.

## What a package that ships DLSS must show

Not in the game yet: a decision for the project's maintainer. NVIDIA's licenses ask a game that ships
these DLLs for:

- **DLSS** (`nvngx_dlss.license.txt`, NVIDIA RTX SDKs exhibit): attribution of the DLSS SDK, with
  NVIDIA's marks (the NVIDIA DLSS name and logo, as NVIDIA provides them), **on the splash screens, in the
  about box if there is one, and in the credits**. NVIDIA may name the game as one that uses DLSS.
- **Reflex** (`reflex.license.txt`): a reference to NVIDIA Reflex for the features made with it, following
  the UI guidelines in the Reflex SDK.
- **Streamline** (MIT): its copyright and license text with the program (`streamline.license.txt`).
- The license files themselves beside the DLLs (the build copies them), and the DLLs unmodified.
- Wording such as "NVIDIA DLSS" and "NVIDIA Reflex" in the settings is NVIDIA's naming; NVIDIA's RTX UI
  guidelines describe the menu's names and order.

## NVIDIA's license (DLSS SDK, `nvngx_dlss.license.txt`)

A summary, not legal advice:

- Distribution: `nvngx_dlss.dll` may be distributed only in object form, inside an application that does
  materially more than the SDK, under terms at least as protective as NVIDIA's.
- The SDK must not become subject to an open source license that would require it to be given in source
  form, licensed for derivative works or redistributed at no charge. The game's MIT code is fine;
  NVIDIA's DLL and headers stay out of the repository and keep their own license.
- No reverse engineering, decompiling or disassembling of the SDK, and no removing its notices.
- Attribution: an application with DLSS shows NVIDIA's marks (the DLSS name and logo) on splash screens,
  in the about box if there is one, and in the credits; NVIDIA may name the application.
- Not for life-critical uses; NVIDIA may update the SDK; no warranty.

Streamline itself (the `sl.*` DLLs and headers) is under the MIT license. NVIDIA Reflex
(`NvLowLatencyVk.dll`, `reflex.license.txt`, for frame generation) has a license of the same kind, with
its own attribution.
