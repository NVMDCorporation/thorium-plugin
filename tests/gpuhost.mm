#import <Metal/Metal.h>
#include "gpuhost.h"

GpuHost::GpuHost() {
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    if (d) queue = (__bridge_retained void*)[d newCommandQueue];
}
void* GpuHost::make(const void* data, size_t n) {
    id<MTLDevice> d = ((__bridge id<MTLCommandQueue>)queue).device;
    id<MTLBuffer> b = [d newBufferWithLength:n options:MTLResourceStorageModeShared];
    if (data) memcpy(b.contents, data, n);
    return (__bridge_retained void*)b;
}
void GpuHost::get(void* out, void* m, size_t n) {
    id<MTLCommandBuffer> c = [(__bridge id<MTLCommandQueue>)queue commandBuffer];
    [c commit];
    [c waitUntilCompleted];                 // everything sent before is done now
    memcpy(out, ((__bridge id<MTLBuffer>)m).contents, n);
}
