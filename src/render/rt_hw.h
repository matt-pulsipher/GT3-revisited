#pragma once

// The ray tracing passes on the GPU's ray tracing hardware (GT3R_VULKAN_EXT builds on a Vulkan device with ray queries:
// VK_KHR_ray_query and VK_KHR_acceleration_structure, e.g. an NVIDIA RTX, an AMD RDNA2 or later, a recent Adreno or
// Mali). RtScene builds its BVH on the CPU as before; the same triangles and instances are handed to the driver, which
// builds its own acceleration structures, and the RAY_QUERY builds of cinema_rt_*.comp (shaders/rt_query.glsl) trace
// them in place of the compute traversal. The shading, the denoising and the picture are the same.
//
// SDL is asked for ray queries through cmake/patches/sdl-gt3r-ray-query.patch and reached through
// sdl-gt3r-vulkan-interop.patch. Other builds, other devices, Metal and OpenGL ES: available() is false and the compute
// traversal runs as before. [video] rt_hardware = off turns it off (default on where it can run).

#include <SDL3/SDL_gpu.h>
#include <cstdint>
#include <memory>

namespace gt3r::render {

class RtScene;

namespace rt_hw {

// Whether the build has it at all (GT3R_VULKAN_EXT).
bool built();

// Device creation (GpuContext::open): asks SDL for ray queries, and for Vulkan 1.2 when nothing asked for a Vulkan
// version (SDL_GPUVulkanOptions). The options are kept here until device creation.
void prepare_device(SDL_PropertiesID props);
// After: whether the device has them.
void device_created(SDL_GPUDevice* device);

// The device has ray queries, and [video] rt_hardware is not off.
bool available();
void set_enabled(bool on);
// "the GPU's ray tracing cores" / why not, for the log and the settings.
const char* describe();

// The acceleration structures of one CinemaPass's scene.
class Scene {
public:
    explicit Scene(SDL_GPUDevice* device);
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    // After RtScene::update this frame, outside any pass: the bottom-level structures RtScene's instances need (built
    // once each, again when its BLAS pool changes) and this frame's top-level structure, recorded into `cmd`, then a
    // barrier for the compute passes. False: nothing to trace on the hardware this frame (the caller traces with the
    // compute traversal).
    bool update(SDL_GPUCommandBuffer* cmd, const RtScene& scene);

    // The RAY_QUERY shaders' uniform slot 1 (shaders/rt_query.glsl's RtQueryUBO), valid after update.
    struct Uniforms {
        uint32_t tlas[4];  // xy: the top-level structure's device address
        uint32_t roots[4]; // x: car root, y: shadow root
    };
    const Uniforms& uniforms() const { return uniforms_; }

    // CPU time of the last update, in milliseconds (for the log).
    double last_update_ms() const { return last_ms_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    SDL_GPUDevice* device_ = nullptr;
    Uniforms uniforms_{};
    double last_ms_ = 0;
};

} // namespace rt_hw
} // namespace gt3r::render
