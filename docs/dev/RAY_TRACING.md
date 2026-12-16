# Ray tracing

Ray tracing in the Full lighting path runs as **compute shaders over our own
BVH**. SDL_GPU exposes no hardware ray tracing (no `VK_KHR_ray_query`), so the
RT cores of the GPU are not used: every ray is a loop in a compute shader that
walks a two-level bounding volume hierarchy in storage buffers. The code is in
`src/render/rt_bvh.{h,cpp}` (acceleration structures), `src/render/cinema_pass.cpp`
(targets, dispatches, denoising) and four shaders in `src/render/shaders/`:
`cinema_rt_shadow.comp`, `cinema_rt_reflect.comp`, `cinema_rt_gi.comp` and
`cinema_rt_temporal.comp`. `cinema_lighting.frag` reads their results.

## Settings

| `config.ini [video]` | Default | Effect |
|---|---|---|
| `ray_tracing = off` | yes | No RT work at all: no BLAS is built, no target is allocated. Sun shadows come from the cascaded shadow maps. |
| `ray_tracing = shadows` | | Ray-traced sun shadows (they replace the shadow maps) and per-lamp visibility for the dynamic lights (headlights, brake lamps, streetlamps). Traced at half definition, at most 1600 × 720. |
| `ray_tracing = standard` | | Shadows, plus ray-traced reflections on car paint, glass and the wet road (closest hit, temporal accumulation, bilateral blur). Half definition, at most 1600 × 720. |
| `ray_tracing = full` | | Standard, traced at full definition (at most 2880 × 1200), the sun with 4 rays a pixel (Vogel disc, contact-hardening penumbrae) instead of 1, plus ray-traced ambient occlusion and one bounce of indirect light, 1 ray a pixel at half definition (at most 1280 × 540) with temporal accumulation. |

The setting only takes effect with `lighting_shading = full`
(`RenderingPasses::rt_mode()` returns 0 otherwise). In the menu it is
*Ray tracing: Off / Shadows only / Standard / Full*. There is no RT-specific
environment variable.

## Acceleration structures

- **BLAS, one per model.** Binned SAH (12 bins), leaves of up to 4 triangles,
  built on the CPU the first time a model is traced. `GpuModel` keeps a light
  CPU copy of its triangles only on Vulkan and Metal devices. The BLASes of
  the active models are packed into one pool of storage buffers, which is
  repacked only when the set of models changes (once per race load in
  practice). Static scenery is never rebuilt.
- **TLAS, every frame, on the CPU.** One instance per leaf: the visible course
  nodes (within 135 m of the camera) and every car part. Two sub-trees are
  appended: cars only (`car_tlas_root`, for road shadows and the cars' lamps)
  and shadow casters (`shadow_tlas_root`, for headlights, culled against the
  headlight cones). Per-frame scratch vectors are reused (thread-local), so a
  frame allocates nothing.
- **Instance flags** (`RtInstFlags`): car, sun caster, light caster, visible in
  reflections, hide glass (cockpit) and **identity** (course nodes, whose
  transform is the identity). For an identity instance the shaders trace the
  ray as it is: no matrix multiply and no BLAS root test, since that root box
  is the TLAS leaf box the ray has just entered.
- **Traversal.** Shadow rays are any-hit (first hit ends the ray). Reflection
  and GI rays are closest-hit; their BLAS stack keeps the entry distance of
  each pushed node, and nodes farther than the current hit are dropped on pop.

## Passes, in frame order

1. `RtScene::update`: TLAS build and upload.
2. `cinema_rt_shadow.comp`: sun visibility (with the blocker distance for
   penumbra width) into an RGBA8 target, and one visibility bit per dynamic
   light (up to 48) into an RG32UI target. Lamps are taken from the 32 × 32
   light-tile mask; at night with TAA on, lamp rays are shared by each 2 × 2
   quad. On the road and scenery the sun is traced against cars only (the
   track's baked shadows stay); on cars it is traced against cars and scenery.
3. Two separable bilateral blurs of the sun term.
4. `cinema_rt_reflect.comp` (standard, full): one closest-hit ray on paint,
   glass and wet road, shaded with the sun, sky and up to 16 lights, then
   `cinema_rt_temporal.comp` and a bilateral blur.
5. `cinema_rt_gi.comp` (full): AO (2.6 m) and one indirect bounce, then
   temporal accumulation.
6. `cinema_lighting.frag` reads the shadow, light-visibility, reflection and
   AO/GI textures (upsampled bilaterally against the full-definition G-buffer).

## Measured costs

The figures were taken on the development PC (RTX-class GPU; the machine was
shared with other builds, so they are indicative), 1280 × 720 window with
`render_scale = 1.5` (1920 × 1080 internal), `msaa = 1`, 6 cars, Full lighting,
`ray_tracing = full`, by repeating one pass N times and comparing frame-time
medians.

| Item | Route 5 (night) | Tsukuba (day) |
|---|---|---|
| TLAS build + upload (CPU) | 0.10 ms, 26 instances, 50 nodes | 0.20 ms, 146 instances, 287 nodes |
| RT share of main-thread CPU time | about 1 % | about 3 % |
| Shadow pass (GPU) | about 1.6 ms | about 0.5 ms |
| Reflection pass (GPU) | about 0.3 ms | about 0.2 ms |
| AO + GI pass (GPU) | about 1.4 ms | about 0.7 ms |
| Shadow bilateral blur (GPU) | under 0.1 ms | about 0.2 ms |

On Route 5 the shadow pass spends about 1.2 ms in BVH traversal and 0.5 ms
elsewhere. Turning every lamp ray off, or skipping the lamp loop entirely,
does not change its time measurably: the time goes to the **sun's 4 rays a
pixel**, not to the lamps.

## Known limits

- **No hardware ray tracing.** The BVH walk runs on shader cores. Using RT
  cores would need `VK_KHR_ray_query` (or Metal ray tracing) in SDL_GPU, that
  is, our own fork of its Vulkan backend.
- **Brake-lamp glow in tunnels.** On Route 5 with the TV camera, the red glow
  of a car's tail lamps on the road is weaker with RT than without (red minus
  green over the patch: 11.4 against 15.8, the same in all three RT modes).
  It is not caused by shadow rays: it stays the same with every lamp ray
  disabled and with RT AO off. It comes from the RT branch of the lighting
  shader, where the road around the car is lit more brightly, so the red reads
  weaker. Not changed.
- **Darker car flanks with RT.** Intended: the paint's reflection term shows
  the dark tunnel walls (`hdr *= mix(1.0, 0.72, ...)`) and RT AO darkens the
  tyres and lower body.
- At most 16 lights in reflections and GI, 48 in shadows.

## Leads

- **Wide BVH (CWBVH, 8-wide compressed nodes, e.g. tinybvh, MIT).** Fewer node
  fetches per ray; the shadow pass is traversal-bound.
- **Sun at 1 ray a pixel with temporal accumulation** in Full, instead of 4:
  would cut most of the Route 5 shadow cost, but changes the penumbrae and
  needs side-by-side proof in motion.
- **Stochastic lamp sampling (simplified ReSTIR)** for scenes with many lamps.
- **Depth-sliced light mask** (the one the light-culling pass now builds) for
  the shadow pass's lamp loop: cheap to adopt, but lamps are not the cost
  today.
