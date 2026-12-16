Research note written on 2026-12-16 for the rendering work described in MODERN_RENDERING.md. Figures marked [E] are estimates; measure before relying on them.

# Rendering research notes

Markers used in the notes: [S]/[V] = verified in a source, [E] = the author's estimate, [M] = from memory.

- [temporal-upscaling.md](temporal-upscaling.md): the FSR 2.x/3.1 pass structure, formulas (jitter, mip bias, disocclusion, accumulation), mobile variants (Arm ASR, SGSR 2), known pitfalls and a minimal in-house TAAU plan.
- [mobile-tile-gpus.md](mobile-tile-gpus.md): quantified rules for tile-based GPUs (Adreno, Mali) under SDL_GPU/Vulkan: load/store ops, LRZ, AFBC/UBWC, G-buffer budget, dynamic cubemap, thermal throttling, and a pass audit checklist.
- [sdl-gpu-vulkan.md](sdl-gpu-vulkan.md): SDL_GPU 3.4.x Vulkan/Metal backend behavior checked in the source code: attachment sizes, sampled depth-stencil, framebuffer cache and the `resolve_layer` bug, cycling, CPU costs, uniforms, recent issues.
- [many-lights.md](many-lights.md): night-time deferred lighting with up to 48 lamps: tiled/clustered/z-binning culling, wave scalarization, cheap attenuation, half-resolution diffuse, fp16, GTAO/SSGI, and what racing games document.
- [software-ray-tracing.md](software-ray-tracing.md): compute-shader ray tracing priorities: fewer rays first, CWBVH traversal, sun and lamp shadows with denoisers, hybrid reflections, RT cores through an SDL_GPU fork, and mobile.
