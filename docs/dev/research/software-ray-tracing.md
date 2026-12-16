Research note written on 2026-12-16 for the rendering work described in MODERN_RENDERING.md. Figures marked [E] are estimates; measure before relying on them.

# Ray tracing in compute shaders for F1RC: state of the art and priorities

Legend: **[S]** = published figure or fact (source at the end of the document); **[E]** = the author's estimate, to be measured on the engine.

## Priorities in brief

1. **Fewer rays before faster rays**: the first 2 to 8x gain comes from reducing the number of rays. The main lever is 1 sun ray per pixel with temporal accumulation instead of 4, then stochastic sampling of lamps instead of one ray per lamp. Accelerated traversal comes next (§3).
2. **Traversal**: move from BVH2 to compressed BVH8 (CWBVH) with a short stack in shared memory. The published gain is 1.9 to 2.1x on incoherent rays (§1).
3. **Reflections**: SSR first, RT only as a fallback, with per-tile classification by roughness (§4).
4. **TLAS**: the current cost is negligible. The only thing left is to check the static/dynamic split (§2).
5. **RT cores**: only through a fork of SDL's Vulkan backend. To be done after points 1 to 3, as an option (§5).

---

## 1. BVH traversal in compute

**Aila & Laine 2009, "while-while"** [S]: an outer loop while the ray is active, an inner loop over nodes, then an inner loop over leaves. The authors add "persistent threads" and speculative traversal, and the kernel then becomes limited by divergence rather than by bandwidth. BVH2 nodes are 64 bytes and contain both child boxes, so both children are tested with a single read (tinybvh's `BVH_GPU` format follows this layout [S]). On modern GPUs, persistent threads bring little [E]. The while-while structure and two-box nodes remain the baseline.

**Stacks**: the per-ray stack in local ("scratch") memory is the main hidden cost in compute. The options:
- a short stack in shared memory (groupshared), for example 8 to 16 entries per thread, with overflow to global memory. This is the common approach [S, Ylitie 2017: the stack is even compressed there];
- **restart trail** (Laine 2010) [S]: 1 bit per level is enough to restart a BVH traversal without a stack. This is useful when shared memory is scarce (mobile). The trade-off is more visited nodes. For kd-trees, a short 3-entry stack visited only 3 % more nodes [S, cited by Laine 2010]. NVIDIA describes in a patent a truncated stack with a 42-bit restart trail [S].
- Recommendation [E]: a 16-entry stack in groupshared, and the restart trail only for the mobile version.

**CWBVH (Ylitie, Karras, Laine 2017)** [S]: a BVH8 obtained by converting a SAH BVH2 in a SAH-optimal way. Each node is 80 bytes, with child boxes quantized to 8 bits per axis relative to the parent node (conservative rounding). Children are traversed in a fixed order based on the octant of the ray direction. The stack is compressed. Result: **1.9 to 2.1x gain on incoherent rays**, with memory equal to 35-60 % of an uncompressed BVH. tinybvh (Bikker, MIT) provides a `BVH8_CWBVH` builder and a reference traversal kernel (OpenCL), to be ported to HLSL [S]. We keep our binned SAH build for the BVH2, then convert it. Expected gain for our rays [E]: x1.5 to x2 on indirect lighting and glossy reflection rays, less on sun shadows, which are coherent.

**Child order**: for closest hit (reflections, indirect), traverse the nearest child first, or use the CWBVH octant order. For shadows (any-hit), stop at the first hit. The order matters little, but visiting the largest child first (the most likely according to the SAH) helps a little [E].

**"Slab" box test** [S, Williams 2005; Majercik 2018]: precompute `invDir` and `-origin*invDir`, and each plane then costs one `fma`. Use branchless `min/max` and compare `tmin <= tmax` including the current `tmax`. Also handle the NaNs from `0*inf` (for example by replacing a zero direction with an epsilon). This is a gain of a few percent, but it costs nothing.

**Triangle**: Möller-Trumbore is the fastest test to compute without precomputation. The watertight test of Woop, Benthin and Wald (2013) [S] avoids leaks on shared edges, for a slightly higher compute cost. Aila & Laine instead use a precomputed "Woop" triangle, i.e. a 48-byte affine transform per triangle: fewer operations, but more memory [S]. Recommendation [E]: Möller-Trumbore with a small epsilon for shadows. Light leaks at edges are only visible on very grazing shadows. Consider the watertight test only if bright dots appear on edges.

**fp16 / quantization**: boxes in fp16 or on 8 bits (CWBVH) reduce bandwidth. Round outward (min down, max up). Triangle vertices stay in fp32, to avoid shadow acne. On mobile, this is a priority [E].

## 2. Dynamic scenes

- **Refit or rebuild** [S, tinybvh docs]: a refit (recomputing boxes bottom-up) is much faster than a rebuild, but quality degrades when the deformation is large. It does not work with spatial splits (SBVH). Our cars are **rigid instances**: there is no BLAS refit or rebuild, only transforms. A refit would only be useful for deformable damage.
- **Wheels and moving parts**: make them separate instances (one wheel BLAS, shared by 4 instances) rather than rebuilding the car's BLAS.
- **TLAS on the CPU**: with 20 cars, 4 wheels each and a few scenery pieces, this is fewer than 150 instances. A SAH build on the CPU takes **a few tens of microseconds**, and the upload is about 10 KB [E]. GPU TLAS builders (Karras 2012 LBVH, Meister & Bittner 2018 PLOC, H-PLOC 2024) only become useful from tens of thousands of instances [S/E]. **Do not build one.**
- **Point to check**: the 550,000-triangle scenery must be a single BLAS, or 4 to 16 BLASes per track sector, never rebuilt. A single large BLAS gives the best BVH quality [E]. Only the car transforms change each frame. If the code currently rebuilds anything other than the TLAS, that is the first CPU gain.
- Overlap of car boxes in the TLAS (tight pack) increases ray cost at the start. This is unavoidable but limited [E].

## 3. Shadows

**The sun**:
- **1 ray per pixel + temporal accumulation** instead of 4: this is the scheme of all AAA games and of the AMD and NVIDIA denoisers. The FidelityFX Shadow Denoiser is **designed for at most 1 ray per pixel with jitter** [S]. Expected gain: about x4 on this item [E]. The sampling cone of the sun disk should be drawn with spatio-temporal blue noise (STBN, NVIDIA 2022), which converges faster.
- **Hybrid shadow map + RT** (AMD FidelityFX Hybrid Shadows) [S]: an 8x8 tile classification sends rays only into penumbra regions or regions where the shadow map is uncertain. Fully lit or fully shadowed tiles cost no rays. Arm also recommends the hybrid approach [S]. On a sunny track, most pixels are clearly lit, so x2 to x5 fewer rays can be expected [E].
- **Distance limit**: clamp `tmax` (for example 150 to 300 m) for the sun. Beyond that, use a cascaded shadow map, or nothing.
- **Flags**: stop at the first hit, without searching for the closest. Arm measures **+42.6 %** on Bistro shadows (Mali G1) from `TerminateOnFirstHit` alone [S]. This is probably already the case in our code, to be checked.
- **Half resolution**: tracing at 1/4 of the pixels and then doing a bilateral upsample guided by depth and normals is acceptable for soft shadows. For sharp shadows (cars on the track), 1 ray per pixel at full resolution is better [E].

**Headlights and lamps (night)**: one ray per lamp per pixel makes cost grow with the number of lamps. The state of the art is **stochastic light sampling**, ReSTIR DI (Bitterli et al. 2020) [S]. Pick 1 to 2 lamps per pixel by weighted resampling (importance = intensity / distance², headlight cone), with temporal and spatial reuse. Then only **one shadow ray per pixel** is cast, regardless of the number of lamps. A simplified version is enough: RIS over the tile's lamps, plus temporal reuse, then the same denoiser as for the sun. Gain [E]: xN, where N is the number of lamps that affect a pixel. Also clamp `tmax` to each lamp's range.

**Lightweight denoisers**:
- **NVIDIA NRD SIGMA** [S]: shadow-only denoiser. It does a per-tile classification pass, a spatial blur whose radius depends on the distance to the occluder, then temporal stabilization. Published cost: **0.30 ms** (0.24 ms without stabilization) on an RTX 4080 at 1440p. For an RTX 2000 Ada (about 4 to 5 times less powerful), one can estimate **1 to 1.5 ms at 1440p, about 0.6 to 0.8 ms at 1080p** [E]. The NRD license is NVIDIA's (not MIT): it can be used as inspiration or integrated separately.
- **FidelityFX Shadow Denoiser** (MIT) [S]: it stores results as bitmasks (32 to 1 in memory) and classifies tiles to skip uniform ones. It goes from 289 reads (17x17 kernel) to 18 scalar reads per pixel, with temporal accumulation and moments. It is the simplest to port to HLSL compute on SDL_GPU.
- **Simplified SVGF** (Schied et al. 2017) [S]: temporal accumulation with variance, then 3 to 5 iterations of an à-trous filter guided by depth and normals. It suits indirect lighting and occlusion; for shadows, it is too expensive compared with the previous two [E].

## 4. Reflections

- **Roughness classification** (FidelityFX SSSR, Hybrid Reflections) [S]: one pass over 8x8 tiles. If roughness exceeds a threshold (for example 0.6), no ray is sent and the environment probe is used. In between, trace at 1 ray per 4 pixels, then reconstruct. For a mirror (paint, windows), trace 1 ray per pixel. A global ray budget caps the cost.
- **SSR first, RT as a fallback** (AMD Hybrid Reflections) [S]: attempt the screen-space reflection (SSR) via hierarchical depth traversal (Hi-Z). The RT ray is only cast if SSR fails (off-screen, hidden object, edge). On a wet road, SSR covers most of it (cars and scenery visible ahead), so x2 to x3 fewer RT rays can be expected [E].
- **Car paint**: cars are small on screen, so the cost is low. Most of the cost of an RT reflection often comes from **shading at the hit point** [S, SEED/PICA PICA and Battlefield V postmortems]. So shade the hit point with a simplified material: albedo plus sun, with shadow read from the shadow map rather than from a new ray.
- **Wet road**: at half resolution, 1 ray per 4 pixels, with temporal handling of reflections (reprojection using the depth of the reflected point, not that of the surface). Denoising is bilateral and follows the vertical stretching typical of wet reflections [E].
- **Indirect and occlusion**: our choice of 1 ray at half resolution is already reasonable. Occlusion ray range can be limited to 2 to 5 m, then switch to a lighting cache (DDGI probes, Majercik 2019 [S]) for distant indirect. The cost becomes fixed, independent of resolution.

## 5. RT cores through SDL_GPU: current status

- SDL_GPU exposes neither acceleration structures nor ray query. I found no official proposal in progress [S, SDL wiki].
- Since SDL 3.4, `SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER` / `SDL_GPUVulkanOptions` makes it possible to **request extra device extensions and feature structures** [S] (the structure changed between versions; check it in the `SDL_gpu.h` in use). So `VK_KHR_acceleration_structure` + `VK_KHR_ray_query` + `bufferDeviceAddress` can be enabled. What is missing, however, is access to the native objects: `VkDevice`, `VkCommandBuffer` and `VkBuffer` with the device address flag.
- **Option A, fork of the Vulkan backend** (recommended if we do it): add 3 functions (create a BLAS or TLAS, build, get the address). The trick is to pass the TLAS to the shader **by its 64-bit address** in a uniform (`OpConvertUToAccelerationStructureKHR`, SPIR-V 1.4+), which avoids touching SDL's fixed descriptor layout [S, SPIR-V specification / [E] feasibility]. HLSL `RayQuery<>` shaders compile to SPIR-V via DXC. For Metal, the equivalent would be needed via `MTLAccelerationStructure`, i.e. a second project.
- **Option B, separate VkDevice**: memory and semaphore sharing between two devices (`VK_KHR_external_memory_win32`). It is complex, with fragile synchronization and a G-buffer copy: **avoid it**.
- **Risks**: maintaining the fork for every SDL release, having two traversal paths to test (software and hardware), and drivers. Expected gain on RTX 2000 Ada: **x3 to x10 on traversal alone** compared with compute [E, common order of magnitude for hardware vs software RT]. Shading and denoising costs stay the same.

## 6. Mobile (Arm, Qualcomm)

- Hardware: Immortalis-G715/G720/G925 and Mali G1 (RTUv2), Adreno 740 and later. **Ray query is the recommended route**, and RT pipelines are slow on RTUv1 [S, Arm]. On Mali, only ray query used to be available [S].
- Arm measures on a hybrid scene: **RT shadows almost free (10.1 ms per frame), shadows + reflections 10.7 ms** [S, Vulkanised 2024]. Published advice: `TerminateOnFirstHit`, a single call to `rayQueryProceed`, few rays per pixel, coherent rays, limit alpha testing, hybrid shadow map + RT [S]. I found no published figure for Adreno 740 on shadows.
- **Software RT in compute on mobile**: the stack in local memory and the bandwidth cost a lot. It is feasible for hard sun shadows at reduced resolution, limited to cars (car BLASes + track plane) with CWBVH or quantized BVH4. It is not realistic for the full set [E]. On mobile, the target is therefore ray query where available, and otherwise shadow maps + SSR, without RT.

## Proposed plan

1. Sun at 1 ray per pixel + STBN + FidelityFX shadow denoiser (ported), then hybrid classification with the shadow map.
2. Night lamps: RIS + temporal reuse (simplified ReSTIR DI), hence 1 shadow ray per pixel.
3. Reflections: roughness classification + Hi-Z SSR + RT fallback, with simplified shading at the hit point.
4. Traversal: CWBVH (ported from tinybvh) + short stack in groupshared.
5. Optional: SDL Vulkan fork for ray query.

Each step is measured with per-pass timestamp queries.

## Sources

- Aila & Laine 2009, *Understanding the Efficiency of Ray Traversal on GPUs*: https://research.nvidia.com/publication/2009-08_understanding-efficiency-ray-traversal-gpus
- Ylitie, Karras, Laine 2017, CWBVH: https://research.nvidia.com/publication/2017-07_efficient-incoherent-ray-traversal-gpus-through-compressed-wide-bvhs (PDF: https://users.aalto.fi/~laines9/publications/ylitie2017hpg_paper.pdf)
- Laine 2010, *Restart Trail for Stackless BVH Traversal*: https://research.nvidia.com/publication/2010-06_restart-trail-stackless-bvh-traversal
- Woop, Benthin, Wald 2013, *Watertight Ray/Triangle Intersection*: https://jcgt.org/published/0002/01/05/
- Majercik et al. 2018, *A Ray-Box Intersection Algorithm*: https://jcgt.org/published/0007/03/04/
- tinybvh (Bikker): https://github.com/jbikker/tinybvh
- Meister & Bittner 2018, PLOC: https://meistdan.github.io/publications/ploc/paper.pdf
- H-PLOC (HPG 2024): https://gpuopen.com/download/publications/HPLOC.pdf
- FidelityFX Denoiser: https://gpuopen.com/manuals/fidelityfx_sdk/techniques/denoiser/
- FidelityFX Hybrid Shadows: https://gpuopen.com/manuals/fidelityfx_sdk/samples/hybrid-shadows/
- FidelityFX SSSR: https://gpuopen.com/fidelityfx-sssr/
- FidelityFX Hybrid Reflections: https://gpuopen.com/manuals/fidelityfx_sdk/samples/hybrid-reflections/
- NVIDIA NRD (SIGMA, costs): https://github.com/NVIDIAGameWorks/RayTracingDenoiser
- Bitterli et al. 2020, ReSTIR: https://research.nvidia.com/publication/2020-07_spatiotemporal-reservoir-resampling-real-time-ray-tracing-dynamic-direct-lighting
- Schied et al. 2017, SVGF: https://research.nvidia.com/publication/2017-07_spatiotemporal-variance-guided-filtering-real-time-reconstruction-path-traced
- NVIDIA STBN 2022: https://research.nvidia.com/publication/2022-07_spatiotemporal-blue-noise-masks
- Majercik et al. 2019, DDGI: https://jcgt.org/published/0008/02/01/
- SEED, *Hybrid Rendering for Real-Time Ray Tracing* (Ray Tracing Gems, ch. 25): https://www.ea.com/seed/news/hybrid-rendering-ray-tracing-gems
- SDL_GPUVulkanOptions: https://wiki.libsdl.org/SDL3/SDL_GPUVulkanOptions
- VK_KHR_ray_query: https://registry.khronos.org/vulkan/specs/1.3-extensions/man/html/VK_KHR_ray_query.html
- Arm, ray query or pipeline: https://learn.arm.com/learning-paths/mobile-graphics-and-gaming/ray_tracing/rt03_ray_traversal/
- Arm, Vulkanised 2024 (hybrid shadows/reflections): https://dev.vulkan.org/user/pages/09.events/vulkanised-2024/vulkanised-2024-Iago-calvo-lista-arm-2.pdf
- Arm, Vulkanised 2026 *Mobile Ray Tracing Demystified*: https://vulkan.org/user/pages/09.events/vulkanised-2026/Mobile-Ray-Tracing-Demystified-Iago-CalvoLista-Arm.pptx.pdf
- Arm, Vulkanised 2023: https://dev.vulkan.org/user/pages/09.events/vulkanised-2023/vulkanised_2023_ray_tracing_delivering_immersive_gaming_experiences_on_mobile.pdf
- Qualcomm, Adreno RT on Turnip (XDC 2024): https://indico.freedesktop.org/event/6/contributions/302/attachments/225/305/Ray%20Tracing%20for%20Adreno%20GPUs%20on%20Turnip%20%28XDC%202024%29.pdf
