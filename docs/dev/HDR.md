# HDR output

On a display with HDR turned on, the game can show the highlights the lighting
passes compute (the sun on paint and glass, lamps, wet reflections) brighter than
the menus' white, up to the display's peak. The rest of the picture, menus and
movies stay as they are in SDR. The option is off by default and is taken at
the start.

## Settings

| `config.ini [video]` | Default | Effect |
|---|---|---|
| `hdr` | `off` | `off`: the SDR output, unchanged. `auto`: HDR when the display reports its HDR on and the swapchain takes an HDR composition. `on`: whenever the swapchain takes one (a display that reports nothing, such as Android before 14). |
| `hdr_peak_nits` | `0` | The brightest the highlights go. `0`: what the display reports. Otherwise 80 to 10000. |
| `hdr_ui_nits` | `0` | The brightness of SDR white: menus, movies and the picture's middle tones. `0`: the display's own SDR brightness (Windows: *SDR content brightness*). Otherwise 80 to 10000. |

Both games have the rows under Settings > Display (*HDR output*, then *HDR peak
brightness* and *HDR menu white* while it is not off). A display, a renderer or
a GPU that offers no HDR greys the row and says why (*no HDR on this display*,
*needs Vulkan*, *needs the 3D renderer*). A change shows *after a restart*. With
HDR on, *Gamma* is greyed: the display sets the brightness.

## How it works

```
GpuContext::open_renderer            (src/render/gpu_context.cpp)
  [video] hdr off -> SDL_CreateGPURenderer, as before (SDR swapchain)
  otherwise: claim the window, ask SDL_WindowSupportsGPUSwapchainComposition
    (HDR_EXTENDED_LINEAR, HDR10_ST2084), hand the window back, then
    SDL_CreateRendererWithProperties(gpu, output colorspace):
      phones and tablets: SDL_COLORSPACE_HDR10 first (PQ, 10 bits)
      then SDL_COLORSPACE_SRGB_LINEAR (scRGB, RGBA16F, 1.0 = 80 nits)
      neither: the SDR renderer
  logs: "HDR output: ..." (composition, swapchain format, SDR white, headroom)

each frame, a 3D view with the lighting passes (CinemaPass) on
  CinemaPass composite -> View3D::hdr_out_ (RGBA16F, linear, 1 = SDR white)
  SDL_RenderTexture(hdr_out_wrapper_)  scRGB texture: SDL scales it by SDR white
our other 8-bit pictures (wrap_texture: the 3D view in Original mode, menu cars
and models, the mirror, gap icons)
  render_picture -> SDL_GPURenderState(srgb_picture.frag): sRGB decode x SDR white
SDL's own textures (UI, text, movies): SDL converts them itself
```

SDL's GPU renderer composes in linear light on an HDR output and scales SDR
content by the window's SDR white level (`SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT`).
It decodes the textures it creates through sRGB formats, but takes a texture it
did not create (`SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER`) as linear: our
8-bit targets go through `render_picture`, whose state decodes them.

### Tone mapping

`cinema_composite.frag` keeps its SDR tone mapping (ICtCp in Rec.2020, paper
white 2.5, toe, linear part, exponential shoulder) and, with `params.z` = the
headroom (the display's peak over SDR white), moves the shoulder's peak from
SDR white to the headroom. The toe and the linear part do not depend on the
peak, so everything below 0.444 of SDR white comes out exactly as in SDR; above
it the HDR curve stays linear where SDR's bends, and bends towards the display's
peak instead. The chroma fade of the brightest colours starts at that peak. The
output is linear (scRGB units of SDR white): below 1 it is what the SDR output
shows (the shader's `c^(1/2.2)` decoded as sRGB, as the display does with the
8-bit picture), above 1 the value itself, continuous at 1.

In the game (`GT3R_HDR_PROBE=4`, Full, 1280x720, `render_scale = 1.0`, frame
300 of a 6-car race): Route 5's target peaks at 3.61 x SDR white with 0.26 % of
the pixels above SDR white, Tsukuba in the wet at 3.20 x with 0.81 % (the wet
road's reflections); no NaN, no negative value. At `render_scale = 1.5`, with
and without `upscaling = quality`, Route 5 peaks at 3.69 and 3.73.

A numpy port of both curves (headroom 4, 6.25 and 12.5; 250 000 colours)
gives the same 8-bit value for every channel up to 176/255 (linear 0.444) and
values above SDR white up to the headroom. At headroom 1 the HDR curve equals
the SDR one to 1e-10.

A display of about 900 nits with SDR white at 200 to 250 nits (an LCD tablet
such as the OnePlus Pad 4) has a headroom of 3.5 to 4.5: the highlights keep
that much range, the middle tones are not compressed for it.

### What stays SDR

A frame goes through the SDR composite and `color_`, as before, when something
reads or adds to `color_` after the composite: the vignette, dissolve or trail
overlays (`hdr_overlay_post`), the mean of several pictures (photo mode,
`accumulate`), a video capture, a transmission picture, a fixed-size render
(exports), and a supersampled picture that is halved first (more than twice the
window). A picture kept for a later dissolve (`keep_last`: replays, the TV view,
the start camera) is shown in HDR and its SDR composite written to `color_` as
well (one more composite on those frames only). Photo and export reads of an
HDR frame (`View3D::read_picture`) turn `hdr_out_` back into the SDR picture on
the CPU (`hdr_to_sdr8`: the same below 0.444, the SDR shoulder above).

The Original mode (no lighting passes) has no HDR range to show: its picture is
drawn through `render_picture` and looks as in SDR. The gamma pass does not run
on an HDR output.

The temporal upscaling (`upscaling`) works with it: the composite runs after
the reconstruction at the picture's own size, into `hdr_out_` the same way.

## Cost

- `hdr = off`: nothing per frame. The pictures are bit for bit the reference
  build's (GT4, 1280x720 window, Route 5, Tsukuba and Tsukuba wet, Original
  and Full, frame 300 of a 6-car race, and Route 5 Full with `upscaling =
  quality`: 0 pixels differ in each).
- `hdr = on` on a display without HDR: it falls back to the SDR renderer; the
  same pictures again (0 pixels differ). One startup query of the swapchain.
- `hdr = on` on an HDR display: the composite writes RGBA16F (8 bytes a pixel)
  instead of RGBA8 and SDL composes into an RGBA16F swapchain. The shader's HDR
  branch is the SDR one with other constants. The extra memory traffic is about
  4 bytes a pixel written and read once (about 33 MB at 3840x2160). With
  `GT3R_HDR_PROBE=4` (the HDR composite and the RGBA16F picture drawn by SDL, on
  the SDR swapchain), Route 5, Full without ray tracing, 6 cars, 3840x2160
  (`render_scale = 3.0` on 1280x720), NVIDIA RTX 2000 Ada, alternated runs, medians of the
  frame interval: 15.06 / 15.22 / 14.98 ms off, 14.89 / 15.15 / 15.52 ms with the
  probe, then 16.68 / 15.93 / 15.85 against 16.14 / 15.88 / 15.68 (a shared
  machine, a build running in the second series): no difference above the
  noise, under 0.1 ms. The compositor's cost of an RGBA16F swapchain on an HDR
  display is not in these numbers.

## Diagnostics

| Variable | Effect |
|---|---|
| `GT3R_HDR_PROBE=<headroom>` | The 3D views tone-map into their HDR target with that headroom though the output stays SDR (SDL clips it at SDR white): the HDR path on any display. |
| `GT3R_HDR_PROBE_DUMP=<file>` | With the probe, each HDR frame's target written there (`HDRPROBE <w> <h>\n` then RGBA half floats), replacing the last. |

The log's `HDR output:` line at the start says what was asked, what the display
and the swapchain offered, the composition chosen, its format, SDR white and the
headroom. A 3D view logs `HDR output: the 3D picture in HDR / in SDR (...)` each
time it changes, with the reason.

## Android

SDL 3.4.22 (`cmake/Dependencies.cmake`, `GT3R_SDL_TAG`; the Android builds fetch
the same tag, `android/fetch-sdl.sh`):

- `SDL_render_gpu.c`, `GPU_CreateRenderer`: only `SDL_COLORSPACE_SRGB` and
  `SDL_COLORSPACE_SRGB_LINEAR` outputs; HDR10 is commented out
  (`/*&& renderer->output_colorspace != SDL_COLORSPACE_HDR10*/`). SDL's main
  branch accepts HDR10 and checks the composition first.
- `SDL_gpu_vulkan.c`: `HDR_EXTENDED_LINEAR` is `R16G16B16A16_SFLOAT` with
  `VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT`, `HDR10_ST2084` is
  `A2B10G10R10_UNORM_PACK32` with `VK_COLOR_SPACE_HDR10_ST2084_EXT`, through
  `VK_EXT_swapchain_colorspace`. SDL sends no `VK_EXT_hdr_metadata`.
- `video/android/*` and `SDLActivity.java` report no HDR: the window's
  `SDL_PROP_WINDOW_HDR_*` properties stay at SDR (headroom 1).

So on Android the game asks the activity (`GT3Activity.displayHdr`, through
`platform/display_hdr.h`): `Display.isHdr()`, `HdrCapabilities`'
desired maximum luminance and, from Android 14, `Display.getHdrSdrRatio()`
(the headroom now). The headroom taken is that ratio, else the peak over 203
nits (BT.2408's reference white). With the HDR output on, the window's colour
mode is set to `COLOR_MODE_HDR` (Android 14 and later). The renderer asks for
HDR10 first on phones and tablets: SDL 3.4.22 refuses it and the scRGB output is
used, which costs twice the swapchain's bytes of PQ on 10 bits. A newer SDL (or
a patch backporting the main branch's HDR10 output, as `sdl-pipeline-cache.patch`
does for the pipeline cache) takes HDR10 with no change here.

### What to check on the device

This was built and checked on Windows without an HDR display. On the tablet
(main target: OnePlus Pad 4, Adreno 840, LCD about 900 nits, Android 16):

1. Set `[video] hdr = auto` (Settings > Display > HDR output > Automatic) and
   restart. `adb logcat | grep -E "HDR output|Display HDR"` should show:
   `Display HDR (the activity's report): known, HDR on, peak ... nits, HDR/SDR
   ratio ...`, then `HDR output: on ...; swapchain HDR scRGB yes ...; the 2D
   renderer's swapchain HDR extended linear (scRGB), format ...`. If HDR10
   shows `yes` and the line says linear, SDL 3.4.22 refused HDR10, as expected.
2. If the row is greyed with *no HDR on this display*, the Vulkan driver offers
   no `EXTENDED_SRGB_LINEAR` swapchain: note the log line (it says which
   compositions the swapchain takes). HDR then needs SDL's HDR10 output.
3. In a race with Lighting & shading at HDR or Full: the sun's reflections and
   lamps brighter than the menu white; the menus, text and movies at their
   usual brightness; the middle tones (road, grass, car bodies in the shade)
   the same as with HDR off. Compare with HDR off on the same replay.
4. The headroom: the log's `headroom` should be about 3.5 to 4.5 on that LCD.
   If highlights look clipped or dim, try `hdr_peak_nits` (900) and
   `hdr_ui_nits` (200 to 250).
5. Frame time: compare `--stats` (or the frame counter) with HDR on and off on
   the same race; the scRGB swapchain doubles the bytes the compositor reads.
6. The dissolves (replay starts, the TV view) and photo mode's saved pictures
   should look as with HDR off.

## Known limits

- Not seen on an HDR display: Windows HDR and Android were not available here.
  The HDR path was checked with `GT3R_HDR_PROBE` (values above SDR white in the
  target, the middle tones of the clipped picture equal to SDR's) and the curve
  with its numpy port; the colours and the brightness on a real HDR display
  remain to be seen.
- The Java part (`displayHdr`, `requestHdrColorMode`) was not compiled here (no
  Android SDK on this machine).
- No HDR metadata is sent (SDL has no `VK_EXT_hdr_metadata`).
- Frames with the overlays (a dissolve's few frames, the replay vignette) show
  the SDR picture.
- SDL scales the picture to the window in the light it composes in: on an HDR
  output linearly, in SDR on the sRGB-encoded values. With a 3D resolution other
  than the window's (`render_scale`), edges of high contrast therefore blend a
  little differently from SDR (the probe's picture at 1.5x: 99.5 % of the pixels
  equal, the rest within a few levels at edges). At the window's own resolution
  the middle tones of the probe's picture equal SDR's to 1/255 (Route 5 and
  Tsukuba wet, every channel below 176/255).
- The settings take effect at the next start.
