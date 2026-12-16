# NVIDIA DLSS

`GT3R_DLSS` builds (Windows, Vulkan; off by default) run NVIDIA DLSS Super Resolution and DLAA in the
place of the renderer's own temporal anti-aliasing, on NVIDIA RTX graphics cards. Everything else, and
every other build, stays as it is.

## Building

    cmake -DGT3R_DLSS=ON ...

- SDL is then built from source (`GT3R_FETCH_SDL`) with `cmake/patches/sdl-gt3r-vulkan-interop.patch`,
  which hands over the Vulkan objects behind an SDL_GPU device, command buffer and texture
  (`SDL_GT3R_*`, declared in `src/render/dlss.cpp`).
- The NVIDIA Streamline SDK (v2.14.16, its release zip, checked by its SHA-256) is fetched at configure
  time. `FETCHCONTENT_SOURCE_DIR_STREAMLINE` points at one already unpacked.
- After the build, `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `nvngx_dlss.dll`,
  `nvngx_dlss.license.txt` and `streamline.license.txt` are copied next to the game. None of NVIDIA's
  files is kept in this repository.
- Only `src/render/dlss.cpp` sees Streamline's headers and `GT3R_DLSS`; other builds compile its stubs.

## Running

`[video] upscaler = temporal | dlss | dlaa` (default temporal: the game's own temporal anti-aliasing and
upscaling) chooses the upscaler, and `upscaling = off | quality | balanced | performance |
ultra_performance` (default off) the size both draw the scene at: two thirds, 58%, half, a third (DLSS
only; the built-in one takes it as Performance). With DLSS, Off is DLAA (`dlaa` says the same). Both
need `lighting_shading = full`; DLSS runs without `temporal_aa`. The Display settings of both games have
an Upscaler row (Built-in, NVIDIA DLSS), greyed with the reason where DLSS cannot run (another build,
Streamline's or NVIDIA's DLL missing beside the game, no NVIDIA RTX card or an old driver), and the
Upscaling row.

At start, `GpuContext::open_sdl_gpu` loads `sl.interposer.dll` from the game's folder (by its full path),
starts Streamline with DLSS (manual hooking: the game records Vulkan itself; no updates downloaded over
the air), and asks SDL for the Vulkan 1.3 instance and device extensions and features DLSS needs
(`SDL_GPUVulkanOptions`). A device that cannot be made with them is made without, and DLSS stays off.
The log says what happened (`DLSS: ...`).

Each frame, `CinemaPass::encode` gives DLSS, instead of running `cinema_taa.frag` or the built-in
upscaler (`encode_upscale`): the lit HDR picture,
the reversed-Z depth, the motion (`cinema_dlss_mv.frag`: `aux_vm_`, and the camera's own where nothing
was drawn), the jitter in pixels and the camera; DLSS writes the anti-aliased picture, which the passes
after it (depth of field, motion blur, bloom, tone mapping) take as theirs. DLSS's auto exposure is used
(the game's exposure comes after).

The scene is drawn at `dlss::render_share` of the picture (`CinemaOptions::upscale`), with the
upscaling's jitter (Halton 2, 3 over 8 / share² places, up to 72 for DLSS) and texture mip bias, and the
passes after DLSS run at the picture's size, as after the built-in upscaler.

## NVIDIA's license (DLSS SDK, `nvngx_dlss.license.txt`)

A summary, not legal advice:

- Distribution: `nvngx_dlss.dll` may be distributed only in object form, inside an application that
  does materially more than the SDK, under terms at least as protective as NVIDIA's.
- The SDK must not become subject to an open source license that would require it to be given in
  source form, licensed for derivative works or redistributed at no charge. The game's MIT code is
  fine; NVIDIA's DLL and headers stay out of the repository and keep their own license.
- No reverse engineering, decompiling or disassembling of the SDK, and no removing its notices.
- Attribution: an application with DLSS shows NVIDIA's marks (the DLSS name and logo) on splash
  screens, in the about box if there is one, and in the credits; NVIDIA may name the application.
- Not for life-critical uses; NVIDIA may update the SDK; no warranty.

Streamline itself (the `sl.*` DLLs and headers) is under the MIT license.
