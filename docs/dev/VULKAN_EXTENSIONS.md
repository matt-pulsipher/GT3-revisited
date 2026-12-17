# Vulkan extensions (GT3R_VULKAN_EXT)

SDL_GPU, the layer the renderer draws through, leaves out a few things Vulkan can do: it keeps no pipeline cache, it
writes four descriptor sets again at every pipeline bind, and it has no ray tracing. `GT3R_VULKAN_EXT` builds SDL from
source with small changes to its Vulkan device that add them, and the renderer uses them where they are there. Every
other build, and every other device, runs as before.

## Building

```
cmake -S . -B build -DGT3R_VULKAN_EXT=ON ...
```

The option is off by default: default builds use the SDL found on the system (MSYS2's on Windows, Homebrew's on macOS).
On, `cmake/Dependencies.cmake` fetches SDL (`GT3R_SDL_TAG`) and applies, after the engine's usual patches:

| Patch | What it changes in SDL's Vulkan device |
|---|---|
| `cmake/patches/sdl-gt3r-vulkan-interop.patch` | The Vulkan objects behind an SDL_GPU device, command buffer and texture (shared with `GT3R_DLSS`, which applies it too; applied once). |
| `android/sdl-pipeline-cache.patch` | One `VkPipelineCache` for every graphics and compute pipeline, loaded from a file when the device is made and written back once pipeline creation has been quiet for 2 s, and at shutdown. The Android build already applied it; desktop builds now do too. |
| `cmake/patches/sdl-gt3r-descriptors.patch` | A graphics pipeline bound after another of the same resource layout keeps the descriptor sets and dynamic offsets bound for that one, and binding the pipeline already bound does nothing. |
| `cmake/patches/sdl-gt3r-ray-query.patch` | Ray queries (`VK_KHR_ray_query`, `VK_KHR_acceleration_structure`, `VK_KHR_deferred_host_operations`, buffer device addresses) when the application asks for them and the device has them all. |

`FETCHCONTENT_SOURCE_DIR_SDL3` can point at an SDL checkout the patches are already applied to (CMake applies no patch
to a source directory given that way). `android/fetch-sdl.sh` applies all four to the APK's SDL (the pipeline cache
first, as it always has); `GT3R_VULKAN_EXT` has to be set for the APK's build to use the ray queries.

## Pipeline cache

Both games name the file: `vulkan_pipelines.cache` in the user data folder (GT3: the cache folder of a launcher's data
folder). Data from another GPU or driver (the header's vendor, device and pipeline cache UUID) is not used, so a driver
update simply builds the cache again. Nothing to set.

## Descriptor sets

SDL_GPU's Vulkan backend allocated and wrote four descriptor sets (vertex and fragment resources and uniforms) at the
first draw after every `SDL_BindGPUGraphicsPipeline`, even between two pipelines of the same layout. Vulkan keeps
descriptor sets bound across pipelines whose pipeline layouts are compatible, and SDL shares one `VkPipelineLayout`
among all pipelines with the same resource counts (most of a race's model pipelines), so with the patch a pipeline
change asks for new sets only when the layout changes. A texture binding, a storage binding or pushed uniform data
still asks for new ones, as before. The picture is the same.

## Ray tracing on the GPU's ray tracing hardware

With `[video] ray_tracing` on (render/cinema_pass.h), the passes trace their rays with compute shaders through a BVH
`RtScene` builds on the CPU (render/rt_bvh.h). On a device with ray queries, `render/rt_hw.*` hands the same scene to
the driver and the passes trace it on the ray tracing hardware instead:

* **Device.** `rt_hw::prepare_device` sets `SDL.gpu.device.create.gt3r.ray_query` and, when nothing asked for a Vulkan
  version, `SDL_GPUVulkanOptions` with Vulkan 1.2 (DLSS's options, Vulkan 1.3, do too). A device made with those options
  that fails is made again without them. `rt_hw::device_created` logs which way the rays go. Phones and tablets ask
  too: SDL turns ray queries on only where the device has them all.
* **Interop.** The scene is built in SDL's own `VkCommandBuffer` (`SDL_GT3R_GetGPUVulkanCommandBuffer`, from the interop
  patch). That call refuses a command buffer with a pass open; SDL keeps its pass flags in debug mode only, so the
  interop patch looks at them in debug mode only (before that fix the stale flags refused the command buffer from the
  second frame on, and the passes traced with compute shaders after one hardware frame).
* **Scene.** After `RtScene::update`, `rt_hw::Scene::update` records into the frame's command buffer, outside any pass:
  a bottom-level acceleration structure for each sub-BLAS the frame's instances reach (built once, with the
  triangles of RtScene's BLAS pool, until the pool changes: `RtScene::pool_version`), then the frame's top-level one
  from RtScene's instances (a ring of four, for the frames in flight), and the barriers for the compute passes.
  Each instance keeps its index in `tlas_insts` as its custom index and gets a mask for the TLAS roots it sits under
  (1 the full TLAS, 2 the cars', 4 the shadow casters', 8 seen in reflections), so one top-level structure serves the
  three roots the compute traversal has.
* **Shaders.** `cinema_rt_shadow.comp`, `cinema_rt_reflect.comp` and `cinema_rt_gi.comp` have `RAY_QUERY` builds
  (`*_rq_comp`, GLSL 4.60, SPIR-V for Vulkan 1.2, no MSL) whose trace functions come from `shaders/rt_query.glsl`; the
  rest of each pass (shading, denoising) is the same code. The top-level structure's address and the roots' masks come
  in a second uniform slot. Triangles are two-sided, as the compute traversal's are; instances that leave out their
  glass (`kRtInstHideGlass`) are tested triangle by triangle, the others are opaque.
* **Fallback.** Another build, another device, Metal, a missing function or a failed build: the compute traversal
  traces, as before, frame by frame.

| Environment | Effect |
|---|---|
| `GT3R_RT_HW=0` | The compute traversal even on a device with ray queries (to compare the two). |
| `GT3R_SDL_KEEP_SETS=0` | SDL writes the descriptor sets at every pipeline bind again, as without the patch (to compare the two). |

The log says which way the rays go (`Ray tracing: on the GPU's ray tracing hardware (Vulkan ray queries)`) and how many
bottom-level structures the hardware path has built (`Ray tracing hardware: N bottom-level structures more ...`).

## Measurements

Measured on an NVIDIA RTX 2000 Ada (70 W, driver 621.14) under Windows, GT4 (NTSC-U), 6 cars, chase view, a 1280 x 720
window (render_scale 1.5: 1920 x 1080, 3.0: 3840 x 2160), medians of the frame interval and of the main thread's work
per frame. The machine was shared with other work while these ran: differences under about 0.5 ms are noise.

**Picture.** Unchanged wherever the hardware is not tracing: with `GT3R_VULKAN_EXT` and without ray tracing, the
pictures of Special Stage Route 5 (night), Tsukuba (day) and Tsukuba (rain), frames 398 and 400, Original lighting
(4x MSAA) and Full (no MSAA), are the same pixel for pixel as a default build's, and the same with
`GT3R_SDL_KEEP_SETS=0`.

With ray tracing, the hardware path against the compute traversal (frame 700, Full lighting, 1920 x 1080 and
3840 x 2160, `shadows`, `standard` and `full`): Tsukuba and Tsukuba in the rain differ by at most 1 pixel in 2 million
more than 8 levels apart (mean 0.02-0.03 of 255); Special Stage Route 5 by 0.006-0.018 % of its pixels, at most 14 of
255 (mean 0.1), on the edges the lamps' shadow rays graze (the hardware's watertight triangle test against the compute
shader's). In motion the two flicker alike: frame 699 to 700 differs by the same mean on both (6.19 on Route 5, 9.33
on Tsukuba in the rain). GT3 (Trial Mountain, PAL) with `shadows`: 1 pixel more than 8 levels apart; with `standard`, 0.7 % of the pixels
(mean 0.26), along the outline of the player's car (its wing and lamps), which looks the same either way: not
traced to its cause yet.

**Ray tracing cost.** Frame interval, best of three runs (the machine was shared; the other runs were up to 3 ms
slower), Full lighting, no MSAA:

| Course | Resolution | No ray tracing | `shadows` compute / hardware | `standard` compute / hardware | `full` compute / hardware |
|---|---|---|---|---|---|
| Route 5 (night) | 1920 x 1080 | 4.8 ms | 7.4 / 5.7 ms | 7.7 / 5.8 ms | 8.8 / 5.7 ms |
| Route 5 (night) | 3840 x 2160 | 15.1 ms | 19.9 / 17.7 ms | 20.3 / 18.1 ms | 19.2 / 16.7 ms |
| Tsukuba (rain) | 1920 x 1080 | 4.9 ms | 4.8 / 4.9 ms | 5.4 / 5.2 ms | 7.2 / 5.9 ms |
| Tsukuba (rain) | 3840 x 2160 | 12.3 ms | 12.3 / 12.4 ms | 13.9 / 13.3 ms | 15.2 / 13.2 ms |
| Tsukuba (day) | 1920 x 1080 | 3.9 ms | 4.0 / 4.0 ms | 4.2 / 4.1 ms | 5.2 / 4.4 ms |
| Tsukuba (day) | 3840 x 2160 | 11.5 ms | 11.6 / 11.6 ms | 11.9 / 11.8 ms | 12.2 / 11.4 ms |

What ray tracing adds to the frame falls by 55 to 80 % where it costs something: Route 5 `full` at
1080p, 4.0 ms to 0.9 ms; at 4K, 4.1 ms to 1.6 ms; Tsukuba in the rain `full`, 2.3 ms to 1.0 ms (1080p) and 2.9 ms to
0.9 ms (4K). The night course's shadow rays toward each lamp are where the compute traversal spent its time. Where the
passes cost little (Tsukuba's `shadows`, a few cars' shadows by day) the two are the same.

**Pipeline cache.** No gain on this machine: NVIDIA's driver keeps its own pipeline cache on disk, so a default build
already starts with its pipelines built (`3D pipelines warmed: 628 in 25 ms`, the passes' in 16 ms). A
`GT3R_VULKAN_EXT` build's first start builds them all once (628 in 366 ms, the passes' in 329 ms: the device is made with
other options, which the driver's cache keys on); its later starts take the same as a default build's (628 in 23 ms).
The file is 4.6 MB. Phones and tablets, whose drivers do not keep pipelines between starts, are where it counts; the
Android build has had it since #480.

**Descriptor sets.** Main thread's work per frame, three runs each, with the patch and with `GT3R_SDL_KEEP_SETS=0`:

| Course | Lighting | Without | With |
|---|---|---|---|
| Route 5 | Original, 4x MSAA | 1.78-1.83 ms | 1.78-1.82 ms |
| Route 5 | Full | 2.13-2.24 ms | 2.12-2.14 ms |
| Tsukuba | Original, 4x MSAA | 1.64-1.69 ms | 1.57-1.62 ms |
| Tsukuba | Full | 2.20-2.63 ms | 2.12-2.55 ms |

About 0.05 ms a frame (2 to 4 %), and less work for NVIDIA's driver thread, which these numbers do not include. It
counts more on a phone's or a tablet's throttled CPU.

## Known limits

* The hardware path asks for Vulkan 1.2. A device that cannot be made that way is made without the options (no ray
  queries); it was not tried on a GPU without ray queries, nor on a phone or a tablet (the OnePlus Pad 4's Adreno 840
  should have them: `android/fetch-sdl.sh` applies the patches, and `GT3R_VULKAN_EXT` has to be set for the APK's build
  to use them).
* `rt_hw` maps a sub-BLAS's triangles from its BVH leaves; a sub-BLAS whose first leaf triangle is not its first triangle
  (none so far) makes the whole frame trace with the compute traversal, with a warning in the log.
* The bottom-level structures of a course are built the first time they are seen (a one-off, in the first
  ray-traced frames of a race), not on a loading screen.
* Metal (macOS, iOS) has no hardware path: the RAY_QUERY shaders have no MSL.
* `GT3R_VULKAN_EXT` takes SDL from source, so a build needs Git and network access the first time (or
  `FETCHCONTENT_SOURCE_DIR_SDL3`).
* A file whose path is given to CMake with another letter case than the disk's (Windows) gets no per-file definitions
  unless they are set with `GT3R_DIR` as given: `cmake/Dependencies.cmake` does so for `rt_hw.cpp`. `dlss.cpp`'s are
  still set from the list directory and miss in that case.
