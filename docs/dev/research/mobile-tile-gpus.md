Research note written on 2026-12-16 for the rendering work described in MODERN_RENDERING.md. Figures marked [E] are estimates; measure before relying on them.

# Rendering on tile-based GPUs (Android tablets): quantified rules for the SDL_GPU/Vulkan port

Legend: **[S]** = sourced (source number in brackets); **[E]** = the author's estimate or deduction, to be checked on a device.

---

## 1. Bandwidth, load/store, passes, MSAA, transient, and what SDL_GPU exposes

**Principle.** On a tile-based GPU (Adreno, Mali, PowerVR), each render pass does, for each tile: a load from memory (if LOAD), on-chip rendering, a write to memory (if STORE). These round trips to main memory are what cost energy, and therefore heat.

Figures measured in the Khronos/Arm "render_passes" sample [S 1]:
- color switched from `LOAD_OP_LOAD` to `CLEAR`: external reads drop from 1,533.9 to 933.7 MiB/s (−600 MiB/s, about −39 %);
- depth switched from `STORE` to `DONT_CARE`: external writes drop from 986.3 to 431.5 MiB/s (−555 MiB/s, about −56 %);
- `vkCmdClear*` instead of `LOAD_OP_CLEAR`: about 6 million extra fragment cycles per second;
- order of magnitude for a 2220×1080 surface, 32 bpp, 60 fps: about 575 MiB/s per surface and per one-way trip (formula w × h × bpp/8 × fps).

Rules [S 1, 2, 3]:
- **Load**: `CLEAR` if the image is not entirely redrawn, `DONT_CARE` if everything is covered (full-screen passes). `LOAD` only if the algorithm really reads the old contents.
- **Store**: `DONT_CARE` for everything that is not used after the pass, in particular depth and MSAA buffers.
- **MSAA**: resolve within the pass (resolve attachment) with the MSAA store set to `DONT_CARE`, never `vkCmdResolveImage`, which makes a round trip to memory [S 2]. Qualcomm: 2× MSAA is "probably practically free", but more samples means more bins [S 3]. An MSAA image is never AFBC-compressed [S 6].
- **Transient**: `VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT` with `LAZILY_ALLOCATED` memory even avoids allocating the memory [S 2]. Caution: on Mali, TRANSIENT usage rules out AFBC [S 6].
- **Extra pass or render target change mid-frame**: you pay at least a full store of each kept attachment, plus a load if you come back to it. Qualcomm recommends merging consecutive passes that write the same color [S 3]. Its example measurement: GMEM loads account for about 9 % of render time [S 4]. Subpass merging yields "more than 10 %" of frame time [S 3]. Going back with `LOAD` to a target already left costs at least 2 × (w × h × bpp) [E].
- **Blit then HUD with LOAD**: avoid (useless round trip) [S 1].

**SDL_GPU (SDL 3.2 to 3.x).**
- Load ops: `LOAD`, `CLEAR`, `DONT_CARE`. Store ops: `STORE`, `DONT_CARE`, `RESOLVE`, `RESOLVE_AND_STORE` [S 7].
- `SDL_GPUColorTargetInfo` exposes `mip_level`, `layer_or_depth_plane` (array layer or cube face), `resolve_texture`, `resolve_mip_level`, `resolve_layer` and `cycle`. `cycle` only applies if `load_op` is not `LOAD`; it avoids synchronization stalls [S 8].
- `SDL_GPUTextureUsageFlags` has no transient or memoryless flag (only 7 flags: SAMPLER, COLOR_TARGET, DEPTH_STENCIL_TARGET, GRAPHICS_STORAGE_READ, COMPUTE_STORAGE_READ, COMPUTE_STORAGE_WRITE, COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE) [S 9].
- There are also no subpasses, input attachments or framebuffer fetch in the public API [S 8, 9]. Each `SDL_BeginGPURenderPass` therefore maps to a separate Vulkan pass, and each pass renders only one layer or face [E, deduced from the API].
- Consequences [E]:
  - the only levers are load/store ops, the number of passes and the formats;
  - deferred lighting necessarily goes through memory;
  - a "throwaway" depth buffer is still allocated, but with store `DONT_CARE` it costs no bandwidth.

## 2. Adreno: LRZ, FlexRender, MRT, UBWC

**What disables LRZ**, according to the official guide [S 3]:
- fixed-function blending;
- stencil usage;
- depth or UAV/SSBO writes in the shader;
- alpha-to-coverage;
- `discard`;
- the `ALWAYS` and `NOT_EQUAL` comparisons.

Two Vulkan-specific cases [S 3]:
- before the Adreno 650, secondary command buffers disable LRZ;
- **a partial MRT write disables LRZ writes**: all opaque draws must write all 4 targets.

Nuances found in the open-source Turnip driver [S 10, 11]:
- **Temporary** disabling, for that draw only: blend, logic op or colorWriteMask, `discard`, `EQUAL`/`NEVER`, a different direction without depth writes.
- Disabling **until the end of the pass**:
  - a change of comparison direction with depth writes; `GREATER` to `GREATER_OR_EQUAL` is still allowed, but `GREATER` to `LESS` disables LRZ;
  - `gl_FragDepth`;
  - SSBO or image writes in the fragment shader.
- **Reusing LRZ across passes**: lost if depth was not stored (STORE), if it is copied or blitted in between, or if the layer or mip changes.

Published gain: Adreno rejects hidden pixels up to 4 times faster than the fill rate [S 3].

**For reversed Z** [E]: keep `GREATER_OR_EQUAL` everywhere in the scene pass, including the sky and decals; never mix with a `LESS`.

**FlexRender (binning or direct).** The driver chooses based on heuristics. Direct mode is favored by:
- few vertices or draws;
- many texture reads in the vertex shader (they are executed twice, once in the position-only shader);
- tessellation or geometry shaders [S 3].

The 128² cubemap and the small blur passes will probably run in direct mode [E].

**Formats and MRT** [S 3]:
- order of preference for color targets: R10G10B10A2, then R11G11B10 (no alpha), then RGBA16;
- fewer simultaneous targets means fewer bins;
- depth: D16 if possible, D24S8 if stencil is needed, otherwise D32.

**UBWC** (Qualcomm compression) is disabled by [S 3]:
- compute usage;
- linear tiling and CPU readback;
- VRS and fragment density maps;
- aliased, mutable or sparse images.

Qualcomm also advises preferring fragment shaders over compute when possible, and separating graphics submissions from dispatches [S 3].

**Half precision**: mediump can be "twice as energy-efficient and twice as fast" in fragment shaders [S 3].

## 3. Mali (Bifrost/Valhall): Arm recommendations

- **Forward Pixel Kill and early-ZS.**
  - FPK is a queue between early-ZS and the shader that kills quads covered by a more recent quad [S 12].
  - It is disabled by late-Z (`discard` that writes depth, depth writes in the shader, side effects) and by reading the destination color (blending, framebuffer fetch) [S 12, 13].
  - Rules: opaque objects front to back, then transparent ones [S 12].
  - Stencil limits reordering [S 12].
  - Micro-triangles reduce FPK efficiency [S 12].
- **Tile budget.**
  - Aim for at most 128 bits per pixel of color to keep the tile pipeline efficient; above that it works, but more slowly [S 14].
  - Recent Malis go up to 256 bits per pixel recommended, by reducing the tile size [S 14].
  - Example of an Arm G-buffer that fits in 128 bits: B10G11R11 (light) + RGBA8 (albedo) + RGB10A2 (normals) + RGBA8 (PBR) [S 14].
- **AFBC.** Measurement: −33 % external writes (788 to 528.6 MiB/s) [S 6]. Required conditions [S 6]:
  - 2D image, 1 sample, optimal tiling;
  - no STORAGE, no TRANSIENT, (sometimes) no TRANSFER_DST;
  - no ALIAS, no MUTABLE_FORMAT;
  - format of at most 32 bpp on G77 and later.
  - On SDL_GPU, `COMPUTE_STORAGE_WRITE` becomes `VK_IMAGE_USAGE_STORAGE_BIT`, so no AFBC [E, probable mapping].
- **Compute that reads the scene.**
  - A FRAGMENT → COMPUTE → FRAGMENT chain creates bubbles where the fragment hardware sits idle; avoid it [S 15].
  - Measurement on a Galaxy S9: bloom in fragment 21.5 ms, in compute 19.8 ms, in compute on two queues 19.4 ms [S 15].
  - Put compute at the start of the frame (skinning, culling) [S 15].
  - A swapchain with STORAGE usage loses AFBC and transaction elimination [S 15].
- **Transaction elimination.** The GPU compares a signature (CRC) per tile and does not write unchanged tiles [S 15, 16]. It is lost if the image has storage usage [S 15]. For a static HUD the gain is real; for a scrolling racing scene it is small [E].
- **mediump/FP16**: Arm recommends it to reduce registers and double throughput on Valhall [S 16, guide 101897]. Positions and UV coordinates of large textures stay in highp [S 2].

## 4. Deferred or forward on mobile

The planned G-buffer is RGBA8 (32) + RGB10A2 (32) + RGBA16F (64) + RGBA8 (32), i.e. **160 bits of color, plus 32 bits of depth**. This exceeds Mali's 128-bit budget [S 14] and adds bins on Adreno [S 3].

Cost without subpass merging (impossible with SDL_GPU) [E, calculation]:
- at 2560×1600 (4.1 Mpx), 20 B/px = 82 MB written, then read back by the lighting pass, plus 16 MB of depth;
- that is about 180 MB per frame, **about 11 GB/s at 60 fps, about 16 GB/s at 90 fps**, before bloom and TAA;
- this is a large share of a tablet's usable LPDDR bandwidth, and the main source of heat.

This is why mobile engines avoid the G-buffer, or keep it only if it stays on-chip (subpasses or PLS/framebuffer fetch) [S 14, 17]. Otherwise they use forward or forward+ (clustered lights computed in compute at the start of the frame) [E, common practice].

**Recommendations [E]:**
1. Default on mobile: single-pass forward (or forward+), with 1 color target (R11G11B10 or RGBA8) plus depth, and only the targets TAA needs (velocity in RG16F, 32 bits).
2. If deferred is kept, bring it down to 128 bits maximum:
   - light R11G11B10;
   - albedo RGBA8, with the material in alpha;
   - normals RGB10A2;
   - velocity RG16F (not RGBA16F, which weighs 64 bits on its own);
   - depth with store `DONT_CARE` if it is not read back (otherwise, read back only once).
3. Shadows and the cubemap must remain separate passes, placed before the scene, never in the middle.

## 5. Dynamic environment map (6 × 128²)

- **Real cost.** With SDL_GPU, 6 faces = 6 passes (one `layer_or_depth_plane` per pass) [S 8], each with `CLEAR`/`DONT_CARE` for depth. In bandwidth terms this is minimal (128² × 6 × 4 B = 393 KB) [E, calculation]. The real cost is **the CPU**: 6 scene traversals and 6 times the draws, on a thermally throttled processor [E].
- **Options, from cheapest to most expensive [E]:**
  - update 1 face per frame (6-frame cycle; at 60 fps a face is at worst 100 ms late), with reduced LOD (sky, distant scenery, no cars);
  - a 3×2-face 2D atlas in a single pass, with 6 successive viewports: 1 load/store instead of 6, but still 6 times the draws;
  - octahedral mapping cannot be rasterized directly (non-linear projection): you must render a cube or an atlas, then convert in a full-screen 2D pass, which is then convenient for mips;
  - dual-paraboloid requires finely tessellated geometry [E].
- **Known bugs and workarounds.**
  - bgfx, issue 3236: under Vulkan, resolve and mip generation of cube framebuffers only processed one face (the first). Fixed by processing 6 layers (`m_numSides`), PR 3290 [S 18]. **Lesson**: visually check that all 6 faces and all mips are up to date.
  - Unity: on Adreno (Snapdragon 855) under Vulkan, render texture mips were written to the wrong place (driver bug). Workaround: no 2^n+1 sizes with mips [S 19].
  - Mali: an MSAA depth resolve via subpass returned default values [S 20].
  - Resulting rules:
    - no MSAA on the cubemap;
    - generate your own mips in fragment passes, face by face, instead of cube blits;
    - power-of-2 sizes;
    - no non-zero `resolve_layer` until it has been tested on Adreno and Mali.

## 6. Thermal throttling: measuring and steering

- **Thermal API** (Android 11 in Java, Android 12 in the NDK) [S 21]:
  - `AThermal_getThermalHeadroom(mgr, s)` returns a value from 0 (no throttling) to 1.0 (`THERMAL_STATUS_SEVERE`). The argument `s` gives a forecast s seconds ahead.
  - **No more than one call every 10 s**, otherwise the function returns NaN; call it from a single thread.
  - If the first call returns 0 or NaN, the API is not supported.
  - Suggested thresholds: about 0.85 for light throttling, about 0.95 for moderate throttling, above 1.0 for severe throttling.
  - `AThermal_registerThermalStatusListener` notifies status changes, but the status is sometimes stuck at NONE: rely on the headroom first.
  - Levers cited by Google: reduce frame rate, fidelity, resolution, or move to the little cores.
- **Performance Hint (ADPF, Android 12+)**: `APerformanceHint_createSession(threads, target_ns)`, then `reportActualWorkDuration` every frame for the game and render threads. The system then sets frequencies as tightly as possible instead of pushing them to the maximum [S 21, 22].
- **Game Mode API (Android 12+)**: read the mode (standard, performance, battery) and apply it to the settings [S 23].
- **Sustainable budget [E]:**
  - aim for about 60 to 70 % of the frame time measured cold; for example, for 60 fps, about 11 ms of GPU and 8 ms of CPU for the main thread;
  - validate with a 20 to 30 minute race, tablet lying flat, logging headroom and frame times;
  - prefer dynamic resolution steps (100 → 85 → 70 %) and a less frequent cubemap over a frame-rate drop mid-race;
  - step back up with hysteresis (headroom < 0.7 for 30 s).

---

## Checklist for the pass audit

1. List every `SDL_BeginGPURenderPass`: targets, formats, bits per pixel, load and store of each attachment.
2. No `LOAD` without a real read of the old contents; no `STORE` without a downstream reader (depth especially).
3. No target left and then resumed within the same frame (otherwise, merge or reorder).
4. Scene color at most 128 bits per pixel; no RGBA16F if two channels are enough.
5. Opaque draws: write all MRTs, no `discard`, no depth writes in the shader, a single comparison direction.
6. Alpha-tested and transparent draws grouped after the opaque ones.
7. Rendered textures without `COMPUTE_STORAGE_*` unless a compute shader really writes them (AFBC/UBWC).
8. No fragment → compute → fragment chain at the end of the frame; post-processing in fragment shaders.
9. Any MSAA resolved within the pass (`RESOLVE`, MSAA with `DONT_CARE`), at most ×2.
10. Cubemap: 1 or 2 faces per frame, reduced LOD, no MSAA, custom mips, all 6 faces checked.
11. Shaders: mediump for color and lighting, highp for positions and UVs.
12. Thermal: headroom every 10 s, Performance Hint session, quality steps, 30-minute test.
13. Tools: Snapdragon Profiler (GMEM loads and stores, LRZ), Arm Performance Studio/Streamline (external bandwidth), AGI (cost per pass).

---

## Sources

1. Khronos Vulkan Samples, "Appropriate use of render pass attachments" — https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html
2. Khronos Vulkan Guide, "Tile Based Rendering Best Practices" — https://docs.vulkan.org/guide/latest/tile_based_rendering_best_practices.html
3. Qualcomm, "Adreno GPU on Mobile: Best Practices" — https://docs.qualcomm.com/bundle/publicresource/80-78185-2/topics/mobile_best_practices.md
4. Qualcomm Snapdragon Profiler, "Avoid GMEM Loads" — https://developer.qualcomm.com/software/snapdragon-profiler/app-notes/avoid-gmem-loads
5. Arm, "Picking the most efficient load/store operations" — https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/picking-the-most-efficient-load-store-operations
6. Khronos/Arm Vulkan Samples, "Enabling AFBC in your Vulkan Application" — https://docs.vulkan.org/samples/latest/samples/performance/afbc/README.html
7. SDL3 wiki, SDL_GPULoadOp / SDL_GPUStoreOp — https://wiki.libsdl.org/SDL3/SDL_GPULoadOp , https://wiki.libsdl.org/SDL3/SDL_GPUStoreOp
8. SDL3 wiki, SDL_GPUColorTargetInfo — https://wiki.libsdl.org/SDL3/SDL_GPUColorTargetInfo
9. SDL3 wiki, SDL_GPUTextureUsageFlags — https://wiki.libsdl.org/SDL3/SDL_GPUTextureUsageFlags
10. Igalia (D. Piliaiev), "Low-resolution-Z on Adreno GPUs" — https://blogs.igalia.com/dpiliaiev/adreno-lrz/
11. Mesa freedreno, "Low Resolution Z Buffer" — https://docs.mesa3d.org/drivers/freedreno/hw/lrz.html
12. Arm, "Hidden surface removal methods in Mali GPUs" — https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/hidden-surface-graphics-removal-methods-in-mali-gpus
13. Arm Community, "If early-Z is disabled, FPK is also disabled?" — https://community.arm.com/support-forums/f/mobile-graphics-and-gaming-forum/51302/if-early-z-is-disabled-fpk-is-also-disabled
14. Arm, "Multiple render targets and tilebuffer" and "Deferred shading on mobile" — https://community.arm.com/support-forums/f/graphics-gaming-and-vr-forum/8530/multiple-render-targets-and-tilebuffer , https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/deferred-shading-on-mobile
15. Arm, "Using compute post-processing in Vulkan on Mali" — https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/using-compute-post-processing-in-vulkan-on-mali
16. Arm GPU Best Practices Developer Guide (101897, Issue 10, rev. 3.4) — https://developer.arm.com/documentation/101897 (PDF: https://documentation-service.arm.com/static/67a62b17091bfc3e0a947695)
17. Arm, "Vulkan subpasses: the good, the bad and the ugly" — https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-subpasses-the-good-the-bad-and-the-ugly
18. bgfx, issue 3236 "Vulkan Backend - incorrect mipmap generation for cubemap frame buffers" (fixed by PR 3290) — https://github.com/bkaradzic/bgfx/issues/3236
19. Unity Issue Tracker, "[Vulkan][Qualcomm 855] Mipmaps of the render texture are written to incorrect areas" — https://issuetracker.unity3d.com/issues/vulkan-qualcomm-855-mipmaps-of-the-render-texture-are-wrote-to-incorrect-areas-of-a-texture
20. Arm Community, "Vulkan multisampled depth resolve via input attachments gives unexpected results" — https://community.arm.com/support-forums/f/graphics-gaming-and-vr-forum/52321/vulkan-multisampled-depth-resolve-via-input-attachments-gives-unexpected-results/176211
21. Android Developers, ADPF "Thermal API" — https://developer.android.com/games/optimize/adpf/thermal
22. Android Developers, ADPF (overview, Performance Hint) — https://developer.android.com/games/optimize/adpf
23. Android Developers, Game Mode API — https://developer.android.com/games/gamemode

Reliability notes:
- The Arm 101897 PDF could not be read here (compressed streams). The Mali points come from Arm and Khronos blogs, forums and samples.
- The historical "Snapdragon Game Developer Guide" pages (developer.qualcomm.com) now redirect to docs.qualcomm.com (source 3).
- The absence of memoryless and subpasses in SDL_GPU was observed in the public API documentation, not in the Vulkan backend code.
- Sources 5, 22 and 23 are cited without having been re-read in detail here.
