#include "app/gles_probe.h"

#include "base/log.h"
#include "platform/device_test_process.h"
#include "render/gpu_context.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <string>

#ifdef SDL_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace gt3r {

namespace {

#if GT3R_GLES
constexpr Uint64 kProbeTimeoutMs = 10000; // no answer by then (a driver that hangs): it does not open

struct Probe {
    bool started = false;
    SDL_Process* process = nullptr;
    Uint64 started_ms = 0;
    std::optional<bool> opens;
};

Probe g_probes[2]; // by GlesKind

const char* probe_arg(GlesKind kind) { return kind == GlesKind::Angle ? "angle" : "driver"; }

void start(GlesKind kind, Probe& p) {
    p.started = true;
    p.started_ms = SDL_GetTicks();
    const std::string exe = platform::own_executable_path();
    if (!exe.empty()) {
        const char* args[] = {exe.c_str(), "--probe-3d", probe_arg(kind), nullptr};
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args);
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
        p.process = SDL_CreateProcessWithProperties(props);
        SDL_DestroyProperties(props);
        if (!p.process) LOG_WARN("OpenGL ES (%s): no probe (%s)", probe_arg(kind), SDL_GetError());
    }
    if (!p.process) p.opens = true; // no way to ask: offer it (a start without it falls back)
}

void poll(GlesKind kind, Probe& p) {
    if (!p.process) return;
    int code = -1;
    const bool exited = SDL_WaitProcess(p.process, false, &code);
    if (!exited && SDL_GetTicks() - p.started_ms < kProbeTimeoutMs) return;
    if (!exited) {
        SDL_KillProcess(p.process, true);
        SDL_WaitProcess(p.process, true, nullptr);
    }
    p.opens = exited && code == 0;
    LOG_INFO("OpenGL ES (%s): %s", probe_arg(kind),
             *p.opens ? "opens here" : exited ? "does not open here" : "no answer in 10 s; not offered");
    SDL_DestroyProcess(p.process);
    p.process = nullptr;
}
#endif

} // namespace

std::optional<bool> run_gles_probe(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--probe-3d") == 0) {
#if GT3R_GLES
#ifdef SDL_PLATFORM_WINDOWS
            // Either probe can load ANGLE (SDL falls back to EGL). Let missing DLL imports
            // like WakeByAddressSingle on Windows 7 fail without a dialog in this child.
            SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
#endif
            return render::gles::probe(std::strcmp(argv[i + 1], "angle") == 0);
#else
            return false;
#endif
        }
    return std::nullopt;
}

std::optional<bool> gles_opens(GlesKind kind, const render::GpuContext* gpu) {
#if GT3R_GLES
    if (gpu && gpu->gles() && (std::strstr(render::gles::description(), "(ANGLE") != nullptr) == (kind == GlesKind::Angle))
        return true;
    Probe& p = g_probes[int(kind)];
    if (!p.started) start(kind, p);
    poll(kind, p);
    return p.opens;
#else
    (void)kind;
    (void)gpu;
    return false;
#endif
}

} // namespace gt3r
