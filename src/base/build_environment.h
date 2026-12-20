#pragma once

// What the compiler says about the build, for the generated build information
// (cmake/ResolveBuildInfo.cmake) only: compiled with the rest, so it is right for each
// architecture of a universal binary and each configuration of a multi-configuration build.

#include <cstdio>
#include <string>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#ifndef GT3R_BUILD_CONFIG
#define GT3R_BUILD_CONFIG ""
#endif

namespace gt3r::build_environment {

inline std::string configuration() { return GT3R_BUILD_CONFIG; }

inline std::string platform() {
#if defined(_WIN32)
    const char* os = "Windows";
#elif defined(__ANDROID__)
    const char* os = "Android";
#elif defined(__APPLE__) && TARGET_OS_IPHONE
    const char* os = "iOS";
#elif defined(__APPLE__)
    const char* os = "macOS";
#elif defined(__linux__)
    const char* os = "Linux";
#else
    const char* os = "Unknown";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    const char* arch = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    const char* arch = "x86_64";
#elif defined(__i386__) || defined(_M_IX86)
    const char* arch = "x86";
#elif defined(__arm__) || defined(_M_ARM)
    const char* arch = "arm";
#elif defined(__riscv)
    const char* arch = "riscv";
#else
    const char* arch = "unknown architecture";
#endif
    return std::string(os) + " " + arch;
}

inline std::string compiler() {
    char buf[64] = "";
#if defined(__clang__)
#if defined(__apple_build_version__)
    const char* name = "Apple Clang";
#else
    const char* name = "Clang";
#endif
    std::snprintf(buf, sizeof(buf), "%s %d.%d.%d", name, __clang_major__, __clang_minor__, __clang_patchlevel__);
#elif defined(_MSC_VER)
    std::snprintf(buf, sizeof(buf), "MSVC %d.%02d.%05d", _MSC_VER / 100, _MSC_VER % 100, _MSC_FULL_VER % 100000);
#elif defined(__GNUC__)
    std::snprintf(buf, sizeof(buf), "GCC %d.%d.%d", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__);
#endif
    return buf;
}

} // namespace gt3r::build_environment
