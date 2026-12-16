Research note written on 2026-12-16 for the rendering work described in MODERN_RENDERING.md. Figures marked [E] are estimates; measure before relying on them.

# SDL_GPU (SDL 3.4.x): Vulkan (and Metal) backend, answers verified in the code

Sources read: a clone of `libsdl-org/SDL`, `main` at commit `5f0346c` (2026-12-16, version 3.5.0 in progress), compared with the tags `release-3.4.20` (2026-11-03) and `release-3.4.22` (2026-11-30) and with the `release-3.4.x` branch. Line numbers refer to `main`. In 3.4.22 they are shifted by about ten lines (for example `FetchFramebuffer` is around 7360 there instead of 7356).

## 1. Attachments of different sizes in the same pass

- **It is allowed, and the framebuffer takes the minimum.** `VULKAN_BeginRenderPass` (`SDL_gpu_vulkan.c:7868`) starts from `SDL_MAX_UINT32`. For each color target and then for depth, it computes `w = info.width >> mip_level` and `h = info.height >> mip_level`, and keeps the smallest (l. 7887-7922, comment *"The framebuffer cannot be larger than the smallest attachment."*). This minimum is used for `VkFramebufferCreateInfo.width/height` (l. 7440-7444, `layers = 1`), for `renderArea` (l. 8038) and for the default viewport and scissor (l. 8054-8066). Metal does the same for viewport and scissor (`SDL_gpu_metal.m:2356`, *"The viewport cannot be larger than the smallest target"*). Vulkan allows it: an attachment may be larger than the framebuffer.
- **Validation does not reject the pass.** `SDL_BeginGPURenderPass` (`SDL_gpu.c:1865-2010`) never compares sizes. It checks the format and sample count of the resolve target, `layer_or_depth_plane < layer_count`, the mip, DEPTH_STENCIL_TARGET usage and at most 255 depth layers. However, in debug mode, it records `max_viewport_width/height = min(widths)` (l. 1987-2003). Afterwards, `SDL_SetGPUViewport` and `SDL_SetGPUScissor` trigger an assertion (*"Viewport size exceeds current render target dimensions"*, l. 2055 and 2084) if the viewport exceeds the smallest target. This minimum ignores the mip offset, so the check is imperfect for mip > 0.
- **Consequence:** anything beyond the smallest target is not rendered, and the behavior is the same on Vulkan and Metal. To render at two resolutions, you need two passes.

## 2. Sampled depth with stencil (D24_UNORM_S8_UINT / D32_FLOAT_S8_UINT + SAMPLER)

- **It is allowed.** `SDL_CreateGPUTexture` (`SDL_gpu.c:1357`) only accepts the usages `DEPTH_STENCIL_TARGET | SAMPLER` for a depth texture. Storage usages are rejected.
- **The sampling view covers depth only.** `texture->aspectFlags = DEPTH | STENCIL` (l. 5753-5758). The full view used by samplers (`fullView`) is created with `aspectMask = texture->aspectFlags & ~VK_IMAGE_ASPECT_STENCIL_BIT; // Can't sample stencil values` (l. 5834). This is fix 86691d32 (02/2025, issue #12192), which removed the validation error *"both STENCIL and DEPTH aspects set"*. Stencil therefore cannot be sampled, since SDL does not expose texture views. On Metal, D24S8 only exists on macOS (`MTLPixelFormatDepth24Unorm_Stencil8`). On iOS, this format returns `MTLPixelFormatInvalid` (l. 162-167).
- **Limits of `SDL_GPUTextureSupportsFormat`.** On Vulkan, the function only calls `vkGetPhysicalDeviceImageFormatProperties` with `SAMPLED_BIT | DEPTH_STENCIL_ATTACHMENT_BIT`, with optimal tiling (l. 11191-11230). It does not check `VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT`. Linear filtering (or hardware PCF) of a depth format is therefore not guaranteed by a `true`. I did not verify this beyond the code: it is a rule of the Vulkan specification. The documentation only guarantees *"D24_UNORM_S8_UINT **or** D32_FLOAT_S8_UINT"* (`SDL_gpu.h:796-803`). D24S8 is missing on AMD GPUs and on many mobile GPUs, so always test both formats.
- **Sampling in the next pass: barriers are automatic.** The default usage of a texture with SAMPLER is `VULKAN_TEXTURE_USAGE_MODE_SAMPLER` (`DefaultTextureUsageMode`, l. 2903-2911). `BeginRenderPass` transitions the subresource to `DEPTH_STENCIL_ATTACHMENT_OPTIMAL` (`PrepareTextureSubresourceForWrite`, l. 6068-6100, *"always do barrier because of layout transitions"*). `VULKAN_EndRenderPass` brings it back to `SHADER_READ_ONLY_OPTIMAL` (l. 8200-8233). The barrier table (l. 2736-2797) synchronizes the early/late fragment test stages (write) with the vertex/fragment shader stages (read). **Sampling in the same pass as the write, however, is undefined.** The backend does not know `DEPTH_STENCIL_READ_ONLY_OPTIMAL`, while the descriptor declares `SHADER_READ_ONLY_OPTIMAL` (l. 5243). The corresponding validation check (*"Texture cannot be simultaneously bound as a depth stencil target and a sampler!"*) is **disabled** by `#if 0` (`SDL_gpu.c:69-105`, issue #13871 still open).

## 3. Write mask and blending per target

- **They are independent for each target.** `CreateGraphicsPipeline` (l. 6533-6549) fills one `VkPipelineColorBlendAttachmentState` per target. The mask is `enable_color_write_mask ? color_write_mask : 0xF`.
- **`independentBlend` is not optional: it is required.** It is always requested (l. 12754-12755, *"near universal support so they are always enabled"*). If the device lacks it, the device is rejected (l. 12243). The header lists it among the Vulkan prerequisites (`SDL_gpu.h:229`). No property lets you do without it, unlike clip distance, depth clamp, anisotropy and first instance. Metal always supports per-attachment blending.
- **A fragment shader that does not write an output bound to a target:** SDL does not handle this, since it does no shader reflection. According to the Vulkan specification (not verifiable in SDL), the value written to an attachment with no matching output is undefined. With `color_write_mask = 0`, nothing is written, so it is safe. Validation layers may still show a performance warning. To keep a target's contents, the safest option is a mask of 0 with `load_op = LOAD` and `store_op = STORE`.

## 4. Framebuffer cache, cubemaps and 2D arrays

- **Key** (`FramebufferHashTableKey`, l. 923-932): the `VkImageView`s of the color targets, the resolve views, the depth view, the width and the height. No format and no render pass. The hash (l. 3648-3670) and the comparison (l. 3673+) cover these fields.
- **The `resolve_layer` bug is confirmed and fixed.** The key built the resolve view from `layer_or_depth_plane` and `mip_level`, whereas the framebuffer was created with `resolve_layer` and `resolve_mip_level`. Two passes that differed only by `resolve_layer` therefore reused the same framebuffer, and the resolve went to the wrong layer. This is issue #16823 (closed on 2026-12-01), fixed by commit 212ad6b (#16867, 2026-11-30), backported to the 3.4 branch (4efb4a0d). **The bug is present in 3.4.20 (l. 7371) and fixed in 3.4.22** (checked in both tags). The current code (l. 7364-7369) uses `resolve_layer` and `resolve_mip_level`.
- **Minor residual bug:** the key adds a resolve view as soon as `resolve_texture != NULL` (l. 7356, same for the render pass key at l. 7254), whereas creation only adds it if `store_op` is RESOLVE or RESOLVE_AND_STORE (l. 7413). Leave `resolve_texture = NULL` when not resolving.
- **Layers.** Each subresource (layer × mip) has its own `VK_IMAGE_VIEW_TYPE_2D` render view with `layerCount = 1` (`CreateRenderTargetView`, l. 4400+; loop l. 5869-5905). Depth uses `CreateSubresourceView`, 2D and one layer. Rendering into a cubemap face (`layer_or_depth_plane = 0..5`) or a 2D array layer works, and each layer has its own cache key. For depth, you need `SDL_GPUDepthStencilTargetInfo.layer` and `.mip_level` (`Uint8`s, hence the 255-layer limit). These fields did not exist in 3.2 (they were padding). They were added by 9603360b (09/2025). Depth arrays have been allowed since a14da0d3 (05/2026, present in 3.4.22). Multisample cubemap and 2D array views are not supported: validation requires 1 sample. You must resolve from a 2D MSAA target, which is exactly the case of the bug above.
- **No eviction:** framebuffers are only destroyed when a view is released (l. 3050-3100, on `Release` or during defragmentation). Each copy of a cycled texture creates its own entries.
- **Metal** correctly passes `resolveSlice` and `resolveLevel` (l. 2323-2325), as well as `depthAttachment.slice` and `.level` (l. 2338-2339). However, `stencilAttachment` receives neither `slice` nor `level` (l. 2344-2348). With a stencil format and `layer > 0`, the stencil may target layer 0. To be checked.

## 5. Cycling

- **How it works** (l. 5952-6040): a container holds N internal resources. If `cycle` is true and the active resource has `referenceCount > 0`, SDL walks the list and takes the first free resource. Otherwise, it **creates a new one**: `CreateBuffer` or `CreateTexture`, with memory allocation, all views, and a barrier transitioning to UNINITIALIZED for a texture. Resources are never returned before the container is released. Transfer buffers are permanently mapped, and `Unmap` does nothing (l. 8819-8850). The steady-state cost is a loop over a few atomic integers.
- **When a reference is released:** in `CleanCommandBuffer`, called only by `Submit` when the command buffer acquired a swapchain (`performCleanups`, l. 10792-10794: `claimedWindowCount > 0 && swapchainRequested`), by `WaitForGPUFences`, `WaitForGPUIdle` or `Cancel`. If you submit several command buffers without a swapchain per frame, resources stay "bound" until the next submission that has one. Cycling then produces more copies, but their number stays bounded after a few frames.
- **Recommendations:** keep **one persistent SDL_GPUTransferBuffer per upload stream**, sized for the per-frame maximum, and call `SDL_MapGPUTransferBuffer(..., cycle=true)` on the **first** map of the frame. Then write at different offsets and use `cycle=false` within the same frame. Otherwise, each new cycled map makes the contents undefined, as for buffers. For the destination GPU buffer, use `cycle=true` on the first `SDL_UploadToGPUBuffer` of the frame if you rewrite everything. For a reused render target, `cycle=true` is pointless with `LOAD`: validation forbids it (`SDL_gpu.c:1899`). With `CLEAR` or `DONT_CARE`, it removes the dependency between frames. With 2 or 3 frames in flight (`MAX_FRAMES_IN_FLIGHT = 3`), expect 2 to 4 copies per cycled resource.
- **Recent fix** not in 3.4.22: 00268e7b (2026-12-09, 3.4.x branch). Memory is now reference-counted during writes, which avoids corruption when defragmentation moves a resource that is being written.

## 6. CPU cost of a submission and of a pass

- **`Submit`** (l. 10779-10955): takes a global mutex (`submitLock`), a barrier to PRESENT for the swapchain, possibly a **defragmentation** (copies), `vkEndCommandBuffer`, a barrier taken from a pool, a single `vkQueueSubmit`, presentation, then, for a submission with a swapchain, one `vkGetFenceStatus` per command buffer in flight, cleanup, release of empty allocations and deferred destructions. Each submission therefore costs a full `vkQueueSubmit`. **Group everything into one or two command buffers per frame.**
- **Render pass:** a **separate** `vkCmdPipelineBarrier` **for each attachment**, on entry and on exit (l. 2806, no batching), then a lookup of the render pass in a hashed cache (key: formats, load/store, samples, l. 908-916) and of the framebuffer in another cache, under a mutex. Then come `vkCmdBeginRenderPass`, followed by the default viewport, scissor and blend constants. At the end, all descriptor sets are invalidated. The documentation sums it up: *"Beginning a new render pass is relatively expensive"* (`SDL_gpu.h:161`).
- **Descriptors:** each command buffer receives a recycled `DescriptorSetCache`, with one pool per layout and `VkDescriptorPool`s of 128 sets (`DESCRIPTOR_POOL_SIZE`, l. 74; `FetchDescriptorSet`, l. 5140-5174). In steady state there is no `vkAllocateDescriptorSets`. However, each `BindGraphicsPipeline` (l. 8086-8125) resets **all** `needNew*` flags to true, without checking whether the pipeline is already bound. The next draw then does a full `vkUpdateDescriptorSets` and `vkCmdBindDescriptorSets` for both stages. Sort draws by pipeline and do not rebind the same pipeline.
- **No VkPipelineCache:** `vkCreateGraphicsPipelines(..., VK_NULL_HANDLE, ...)` (l. 6743). Create all pipelines at load time, never during a frame.

## 7. Uniforms: they are not push constants

- There are **no push constants** in the layouts (`pushConstantRangeCount = 0`, l. 4092 and 4198). `SDL_PushGPU*UniformData` → `VULKAN_INTERNAL_PushUniformData` (l. 7783+) does a `memcpy` into a **32 KiB** uniform buffer (`UNIFORM_BUFFER_SIZE`, `SDL_sysgpu.h:37`), permanently mapped and taken from a pool. Each call consumes `align(length, minUniformBufferOffsetAlignment)` bytes: 256 on many GPUs, often 64 or less on NVIDIA and mobile. The buffer is bound as `UNIFORM_BUFFER_DYNAMIC` with a fixed range of **4096 bytes** (`MAX_UBO_SECTION_SIZE`, l. 73, 5323). **The maximum usable size is therefore 4 KiB per slot**, and `length` is not validated anywhere. A push only changes the dynamic offset, which is applied on the next draw by a new `vkCmdBindDescriptorSets`. About 7 to 120 pushes fill a buffer; then another one is taken and the uniform descriptor set is rewritten.
- **4 slots per stage** (vertex, fragment, compute): `MAX_UNIFORM_BUFFERS_PER_STAGE = 4`, validated (`SDL_gpu.c:1787`, commit bd29d60d, 12/2025). The data stays valid until the next push **within the same command buffer** only (a2d19ec7). Metal aligns to 256 bytes in a 32 KiB buffer (`SDL_gpu_metal.m:3010-3014`).
- **Advice:** at most one push per slot and per draw. Put per-frame data in slot 0, pushed once. Beyond about one matrix per object, use a storage buffer indexed by instance (`SDL_gpu.h:169`).

## 8. Recent issues and fixes (2025-2026)

- **#16823 / 212ad6b**: `resolve_layer` key, fixed in 3.4.22 (see §4).
- **#12192 / 86691d32**: stencil aspect removed from the sampling view (3.2.x).
- **#13871 (open)**: reading and writing the same texture, including depth read during the depth test. Validation is disabled.
- **#12487 (open)**: cubemap `SDL_UploadToGPUTexture` on Vulkan, granularity or extent errors on some GPUs.
- **#16392 (open)**: several slices of a 3D texture bound as targets cause barrier errors (depends on maintenance9).
- **MSAA**: 1a2ba3b9 / #12670 (09/2026), readable multisample textures. 03b14f52 (08/2025), resolve reference indices on Vulkan. 1fc09349 (11/2025), sample count of the depth pre-pass. #14500, depth-only pass with an MSAA change.
- **Android, Adreno and Mali**: #12652 (closed), `shaderClipDistance` made optional (`SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN`). 190b902f, e5731f9b, 2a92a3c9 (late 2025), surface or swapchain recreation when returning from the background. 3939fb03 / #15322 (04/2026), `VK_ERROR_SURFACE_LOST_KHR`. #12950 and #12957, orientation. #14171 (open), emulator with 16 KiB pages. I found **no issue specific to Adreno or Mali** on SDL_GPU.
- **Viewport**: #16577 / 66f946e9, false viewport assertion on a depth-only pass.
- **`mip_lod_bias`**: it **exists** in `SDL_GPUSamplerCreateInfo` (`SDL_gpu.h:1687`). It is passed to `VkSamplerCreateInfo.mipLodBias` on Vulkan (l. 6799) and to `MipLODBias` on D3D12. **It is ignored on Metal** (`SDL_gpu.h:1668`: *"mip_lod_bias is a no-op for the Metal driver… must be applied via shader"*). It is not clamped by `maxSamplerLodBias`. I found no open issue about it.

## URLs

- https://github.com/libsdl-org/SDL/blob/main/src/gpu/vulkan/SDL_gpu_vulkan.c
- https://github.com/libsdl-org/SDL/blob/main/src/gpu/SDL_gpu.c
- https://github.com/libsdl-org/SDL/blob/main/src/gpu/metal/SDL_gpu_metal.m
- https://github.com/libsdl-org/SDL/blob/main/include/SDL3/SDL_gpu.h
- https://github.com/libsdl-org/SDL/issues/16823 and https://github.com/libsdl-org/SDL/pull/16867
- https://github.com/libsdl-org/SDL/commit/212ad6b9785c0380e7fe66293a62772e9143a8af
- https://github.com/libsdl-org/SDL/issues/12192
- https://github.com/libsdl-org/SDL/issues/13871
- https://github.com/libsdl-org/SDL/issues/12487
- https://github.com/libsdl-org/SDL/issues/16392
- https://github.com/libsdl-org/SDL/issues/12652
- https://github.com/libsdl-org/SDL/issues/12670
- https://github.com/libsdl-org/SDL/issues/16577
- https://github.com/libsdl-org/SDL/issues/15322
- https://wiki.libsdl.org/SDL3/CategoryGPU
- https://wiki.libsdl.org/SDL3/SDL_GPUSamplerCreateInfo
- https://moonside.games/posts/sdl-gpu-concepts-cycling/
