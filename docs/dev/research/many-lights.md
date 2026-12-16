Research note written on 2026-12-16 for the rendering work described in MODERN_RENDERING.md. Figures marked [E] are estimates; measure before relying on them.

# Deferred lighting at night: culling, evaluation, SSGI/GTAO, racing game practices

Context: up to 48 lamps (street lights, patterned headlights, tail lights), full-screen pass at 4K, 32x32 tiles with a 64-bit mask, ~3.5 ms on an RTX 2000 Ada; future target: Android tablet.

Convention: **[S]** = stated by a source (number in brackets, list at the end of the document); **[E]** = the author's estimate or reasoning, to be measured.

---

## 1. Light culling

### State of the art
- **Tiled** (Olsson & Assarsson 2011 [1]): 2D screen grid; each tile has a frustum bounded by the min/max depth of its pixels. Known flaw: at object edges, the min/max interval covers all the empty space between foreground and background, hence many false positives.
- **Clustered** (Olsson, Billeter, Assarsson, HPG 2012 [2]): 3D grid (x, y, exponential depth slice). Depth is split a priori, which removes the discontinuity problem.
- **2.5D culling** (Harada, SIGGRAPH Asia 2012 [3][4]): the 2D tile is kept, but its [zmin, zmax] interval is split into 32 cells; one 32-bit mask records the cells occupied by pixels, another the cells touched by the light, and the light is kept if `maskTile & maskLight != 0`. [S] According to the slides: less than 10 % overhead compared with the original culling, 4 bytes of local memory per group, significantly fewer false positives.
- **Z-binning** (Drobot, *Call of Duty: Infinite Warfare*, SIGGRAPH 2017 [5][6]): [S] lights sorted by depth on the CPU, depth range split into uniform slices, 16-bit table (min and max light index per slice). At render time, the 2D tile list is combined with the slice range in Z. This gives the precision of clustered at the memory cost of tiled.
- **Doom 2016** [7][8]: [S] clustered forward, logarithmic grid, up to 256 lights, 256 decals and 256 cubemaps per cluster; 16x8x24 grid according to Courrèges' analysis [8].
- **Unity HDRP** [9]: [S] coarse pre-pass on 64x64 "big tiles", then fine FPTL lists (*fine pruned tiled lighting*) in 8x8 tiles for deferred opaque and clusters (16x16 in 2D) for transparent; cap of 63 lights per tile in recent versions. The "fine" pruning tests lights against the actual pixels of the tile.
- **Filament** (Google, mobile) [10]: [S] froxels **computed on the CPU** (JobSystem, in batches of 32 lights), 16 exponential slices between 5 m and 100 m by default, at most 8192 froxels (about 4096 with a 16 KB UBO), square side a multiple of 8 px chosen according to resolution, per-froxel bitset compacted into a 16-bit list, reuse of the neighbor's list if identical, cap of 256 lights, minimum cone of 0.5° to avoid floating-point issues. There is no culling compute shader on mobile, and this is a deliberate choice.

### Spotlight cones
- [S] The optimal bounding sphere of a cone of length L and half-angle a is: if a > π/4, center = O + cos(a)·L·F and radius = sin(a)·L; otherwise, center = O + L/(2cos a)·F and radius = L/(2cos a) [11]. This is the coarse test to keep.
- [S] Cone test against the bounding sphere of the tile, or of the froxel [11]:
```glsl
bool coneVsSphere(vec3 O, vec3 F, float L, float cosA, float sinA, vec4 s) {
    vec3  V = s.xyz - O;
    float vv = dot(V, V), along = dot(V, F);
    float d = cosA * sqrt(max(vv - along*along, 0.0)) - along * sinA;
    return !(d > s.w || along > s.w + L || along < -s.w);
}
```
- [E] Headlights are long, narrow cones (range 50 to 100 m, half-angle 15 to 25°). Their bounding sphere is very large, hence the value of the exact test. Quantify false positives with a debug view that shows the number of lights per tile.

### Recommendation for this engine (48 lights, so a single uint64)
**[E] Z-binning as a bitmask**, a direct adaptation of Drobot for fewer than 64 lights:
1. CPU: for each Z slice (64 to 128 linear or exponential slices over 0–300 m), compute `zmask[k]` = the set of lights whose view-space [zmin, zmax] interval overlaps the slice. That is 1 KB of UBO and costs almost nothing.
2. GPU: the current 2D tile mask (already computed); per pixel, `m = tileMask & zmask[bin(z)]`.
Result: the precision of clustered without a 3D grid. This is decisive in a night race, where a tile near the horizon contains both the nearby road and the distance, so the tile's min/max interval filters nothing. The headlights of a car 80 m away then no longer touch road pixels at 5 m. Expected gain of 20 to 50 % on the lighting pass depending on the scene; to be measured.

**Tile size [E]**: at 4K, 32x32 gives 8160 tiles, which is fine for 48 lights. With z-binning, a finer size gains almost nothing, because 2D culling is no longer the limiting factor. On tablet (1080p to 1440p), switch to 16x16. The cost of compute culling is negligible at this scale: 8160 tiles x 48 tests, i.e. less than 0.05 ms.

## 2. Evaluation

### Wave-uniform branches (scalarization)
[S] This is Drobot's technique [5] ("scalarization" of the loop); see the Khronos subgroups tutorial [12] for the GLSL functions. The mask is merged across the wave, then walked uniformly: light data reads become scalar (SGPR/uniform) and the loop no longer diverges.
```glsl
#extension GL_KHR_shader_subgroup_arithmetic : require
uvec2 m = uvec2(tileLo & zLo, tileHi & zHi);          // no need for int64
uvec2 w = uvec2(subgroupOr(m.x), subgroupOr(m.y));      // union across the wave
while (w.x != 0u) { uint i = findLSB(w.x); w.x &= w.x - 1u;
    if ((m.x & (1u << i)) != 0u) shade(i); }            // same for w.y (+32)
```
[E] With spatially coherent lamps, the per-wave union adds few lights, while loads and control flow become scalar. Typical gain reported in the industry: 10 to 30 % [E]. On Android, check `subgroupSupportedOperations` (recent Adreno and Mali: yes); SDL_GPU passes SPIR-V through, so it is usable, but a fallback without subgroups is needed.

### Test order in `shade(i)` (early exit, cheapest to most expensive) [E]
1. `d² < r²` (range); 2. `NdotL > 0`; 3. cone mask (spot); 4. headlight pattern (one texture read in light space, or an analytic pattern); 5. diffuse; 6. GGX + clear coat, only if attenuation exceeds a threshold (about 1/255 of the output luminance).
Sort lights by type on the CPU (point, spot, patterned headlights): bits of the same type are contiguous, and branches stay coherent within the wave.

### Cheap finite-range attenuation
[S] UE4/Karis [13] and Filament [10]: `E = I / max(d², 0.01²) · saturate(1 − (d²/r²)²)²`. With a precomputed `invR2`, this is about 5 operations without an expensive division. Spot: `t = saturate(dot(L, dir)·scale + offset)` then `t*t` [10], with scale and offset precomputed on the CPU.
[S] Singularity-free variant: Yuksel 2020 [14].

### Separating diffuse and specular, diffuse at half resolution
- [S] Joint bilateral upsampling (Kopf et al. 2007 [15]) uses weights based on full-resolution depth and normal: `w = wBilin · exp(-|Δz|/σz·z) · pow(max(dot(n, nLow), 0), 8)`.
- **Pitfalls [E]**: (a) the sharp headlight beam pattern and the cut-off line would smear: keep headlights at full resolution, or apply half resolution only to street lights; (b) thin edges (fences, wheel spokes) cause halos or holes, hence the need for a "closest in depth" fallback when all weights are low; (c) normal map details must not be lost: compute irradiance at half resolution, then multiply it by the full-resolution albedo, without modulating by the detailed normal; (d) the clear coat GGX specular stays at full resolution, and it is the most ALU-expensive part.
- [E] Realistic gain: only 25 to 40 % of the pass, since specular stays at full resolution. Z-binning and scalarization come first; half-resolution diffuse is mostly useful on tablet.

### fp16
[E] On Ada (GeForce), non-tensor FP16 has the same throughput as FP32: on the RTX, the only gain is registers and occupancy. On Adreno and Mali, FP16 throughput is roughly doubled and register bandwidth reduced, which makes it a real gain on tablet. Put in `mediump`/`float16_t`: colors, N·L, attenuation, Fresnel. Keep in fp32: positions, squared distances beyond about 250 m (fp16 max = 65504), and the GGX D term at very low roughness (overflow; clamp it).

### Light budget [E]
48 real lights are only needed up close. Proposal: real headlights for the 4 to 6 nearest cars; beyond that, an emissive sprite plus a light "pool" as a decal on the road. Tail lights: a single point light per car (left/right merged) with a small range (3 to 5 m), or emissive and bloom only.

## 3. Cheap SSGI and GTAO

- [S] **Original GTAO** (Jimenez et al. 2016 [16]): half resolution, 1 slice per pixel, 12 samples per slice, rotations and offsets distributed over time, then spatial and temporal denoising; about 0.5 ms on PS4 at 1080p according to the paper.
- [S] **XeGTAO** (Intel) [17]: High preset (3 slices x 6 steps, 18 samples per pixel, full resolution): 1.4 ms at 4K on RTX 3070, 0.56 ms at 1080p on RTX 2060, 2.39 ms at 1080p on Iris Xe iGPU; Medium ≈ 2/3 of High, Low ≈ 2/3 of Medium; depth-aware 5x5 denoising, temporal accumulation left to TAA. **Bent normals**: +25 % cost, stored in the RGB of an RGBA8 texture with AO in alpha.
- [S] **Visibility bitmask** (Therrien et al. 2023 [18]): replaces the two horizons with a 32-sector mask. It provides AO and indirect lighting in the **same** march and handles thin objects.
- **Recommendations [E]**:
  1. Merge GTAO and SSGI into a single pass (horizons or bitmask): depth is sampled only once, for an estimated saving of 30 to 40 % of the current 1.5 ms.
  2. 1 slice x 4 to 6 steps per pixel, slice angle rotated every frame (blue noise or a spatio-temporal sequence over 4 to 6 frames) and accumulation by reprojection (history with depth-based rejection), as in the GTAO paper.
  3. On tablet, quarter resolution plus reprojection, or checkerboard half resolution (1 pixel in 4 recomputed per frame, the other 3 reprojected).
  4. Pitfalls of a racing game's fast camera: disocclusion is frequent at the edges; increase the spatial blur weight where the history is rejected. The road scrolling under the camera reprojects well.
  5. At night, ambient AO is weak; SSGI (headlights bouncing off the road and walls) matters more. GTAO can drop to Low.

## 4. Night racing games: what is documented

Little has been published about the headlights themselves; most of what follows comes from interviews or observation.
- [S] *Forza Horizon 2*: "every light is dynamic"; headlights modeled with aberration (including chromatic) from a real optical unit, dynamic street lights [19].
- [S] *Forza Motorsport 4* (Turn 10): "multiple headlight projections with multiple shadows are expensive even with tricks", hence compromises to hold 60 fps [20]. [Anecdotal, forum] In *Forza Motorsport 7*, headlight shadows are reportedly cast only by cars [21].
- [S] *Need for Speed Heat* (Frostbite, SIGGRAPH 2020): sparse GPU grid of irradiance probes for indirect lighting by day and by night, a new material system and combined reflections for cars [22].
- [S] *Doom 2016* handles decals in the same cluster as lights [7][8]: this is the natural route for street light "light pools" as decals.
- No source found for *GT7* or *ACC* on headlights. Polyphony presented its "Iris" RT (GT Sport, CEDEC 2018) and its HDR pipeline (SIGGRAPH 2025, CEDEC 2026) [23].
- **Common practices, unsourced [E]**: a single shadow map per player car, with a spotlight centered between the two headlights (or no shadow, only screen-space occlusion); beam pattern as a texture (cookie); street lights whose pool is baked into the lightmap or the road's emissive, with only the 8 to 16 nearest as dynamic lights; glows and volumetric cones as additive cards ("light cards") rather than true volumetric fog.

## Suggested order and estimated gains [E]
1. Bitmask z-binning + exact cone test: -20 to -50 % on the lighting pass.
2. Subgroup scalarization + early-out test order + sorting by type: -10 to -30 %.
3. Light budget (LOD for headlights and tail lights): scene-dependent, often the largest gain.
4. GTAO + SSGI merge, 1 slice and temporal accumulation: about 1.5 ms brought down toward 0.8 ms.
5. Tablet: fp16, 16-pixel tiles, half-resolution street light diffuse, quarter-resolution AO/GI.
Plausible target on the RTX 2000 Ada at 4K: 1.5 to 2 ms for direct lighting, instead of 3.5 ms.

## URLs
1. Olsson & Assarsson, Tiled Shading (JGT 2011) — https://www.cse.chalmers.se/~uffe/tiled_shading_preprint.pdf
2. Olsson, Billeter, Assarsson, Clustered Deferred and Forward Shading (HPG 2012) — https://www.cse.chalmers.se/~uffe/clustered_shading_preprint.pdf
3. Harada, A 2.5D Culling for Forward+ (SIGGRAPH Asia 2012) — https://es.slideshare.net/takahiroharada/a-25d-culling-for-forward-siggraph-asia-2012
4. Harada et al., Forward+ (Eurographics 2012) — https://diglib.eg.org/handle/10.2312/conf.EG2012.short.005-008 ; AMD patent (32-bit mask) — https://patents.google.com/patent/US10803655
5. Drobot, Improved Culling for Tiled and Clustered Rendering (SIGGRAPH 2017) — https://www.advances.realtimerendering.com/s2017/2017_Sig_Improved_Culling_final.pdf
6. Activision Research — https://research.activision.com/publications/archives/improved-culling-for-tiled-and-clustered-rendering-in-call-of-dutyinfinite-warfare
7. Sousa & Geffroy, The Devil is in the Details: idTech 666 (SIGGRAPH 2016) — https://www.advances.realtimerendering.com/s2016/Siggraph2016_idTech6.pdf
8. Courrèges, DOOM (2016) Graphics Study — https://adriancourreges.com/blog/2016/09/09/doom-2016-graphics-study
9. Unity HDRP (SIGGRAPH 2018) — https://www.advances.realtimerendering.com/s2018/Siggraph%202018%20HDRP%20talk_with%20notes.pdf ; pipeline comparison — https://docs.unity.cn/Documentation/Manual/render-pipelines-feature-comparison.html
10. Filament: documentation — https://google.github.io/filament/Filament.md.html ; Froxelizer — https://github.com/google/filament/blob/main/filament/src/Froxelizer.cpp
11. Wronski, Cull that cone! — https://bartwronski.com/2017/04/13/cull-that-cone/
12. Khronos, Vulkan Subgroup Tutorial — https://www.khronos.org/blog/vulkan-subgroup-tutorial
13. Karis, Real Shading in Unreal Engine 4 — https://cdn2.unrealengine.com/Resources/files/2013SiggraphPresentationsNotes-26915738.pdf
14. Yuksel, Point Light Attenuation Without Singularity (2020) — http://www.cemyuksel.com/research/pointlightattenuation/
15. Kopf et al., Joint Bilateral Upsampling (2007) — https://johanneskopf.de/publications/jbu/
16. Jimenez et al., Practical Real-Time Strategies for Accurate Indirect Occlusion (2016) — https://www.activision.com/cdn/research/Practical_Real_Time_Strategies_for_Accurate_Indirect_Occlusion_NEW%20VERSION_COLOR.pdf
17. Intel XeGTAO — https://github.com/GameTechDev/XeGTAO
18. Therrien et al., Screen Space Indirect Lighting with Visibility Bitmask (2023) — https://arxiv.org/abs/2301.11376
19. Forza Horizon 2, dynamic lights — https://gamingbolt.com/forza-horizon-2-on-xbox-one-has-fully-dynamic-lights
20. Tech Analysis: Forza Motorsport 4 — https://primagames.com/news/tech-analysis-forza-motorsport-4-1411180
21. Forza forum (anecdotal) — https://forums.forzamotorsport.net/t/xbox-one-x-a-few-questions-about-graphics/90567
22. Garcia, Lindqvist, Brinck, Hustle by Day, Risk it all at Night (NFS Heat, SIGGRAPH 2020) — https://history.siggraph.org/?p=78951 ; DOI 10.1145/3388767.3407314
23. GT Sport "Iris" (CEDEC 2018) — https://www.gtplanet.net/?p=81164 ; other graphics analyses of GT7 — https://www.gtplanet.net/why-gran-turismo-7-graphics-look-20250902/
