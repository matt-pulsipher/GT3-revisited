#include "platform/memory_usage.h"

#import <Metal/Metal.h>

namespace gt3r::memory {

// SDL's Metal backend uses the system default device. On Apple silicon these resources share RAM with the CPU.
std::string metal_usage() {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return {};
    std::string text = "Metal allocated " + std::to_string(device.currentAllocatedSize >> 20) + " MiB";
    if (@available(macOS 10.12, iOS 16.0, *))
        text += " (recommended working set " + std::to_string(device.recommendedMaxWorkingSetSize >> 20) + " MiB)";
#if !__has_feature(objc_arc)
    [device release];
#endif
    return text;
}

} // namespace gt3r::memory
