#include "test_framework.h"

#include "platform/drm_memory.h"
#include "platform/memory_usage.h"

TEST(memory_usage_game_log) {
    const auto text = gt3r::memory::usage();
    CHECK(text.starts_with("game RAM "));
    CHECK(text.find(", GPU ") != std::string::npos);
#if defined(__APPLE__) || defined(_WIN32) || defined(__linux__)
    CHECK(gt3r::memory::resident_bytes() > 0);
    CHECK(text.find(" MiB") != std::string::npos);
#endif
}

TEST(memory_drm_vram_counts_each_client_once) {
    gt3r::memory::DrmMemory drm;
    drm.add("drm-client-id:\t1\ndrm-total-vram:\t42 MiB\n");
    drm.add("drm-client-id: 2\ndrm-resident-vram: unknown\n");
    CHECK(!drm.resident);
    drm.add("drm-client-id: 1\ndrm-resident-vram: 0 KiB\n");
    CHECK(drm.resident == 0);
    const auto file = "drm-pdev: 0000:03:00.0\ndrm-client-id: 5\ndrm-memory-vram: 2048 KiB\ndrm-resident-vram: 2 MiB\n";
    drm.add(file);
    drm.add(file);
    drm.add("drm-pdev: 0000:05:00.0\ndrm-client-id: 5\ndrm-memory-vram: 1024 KiB");
    CHECK(drm.resident == 3 * 1024 * 1024);
}
