#import <Metal/Metal.h>

#include "gpu.h"

std::shared_ptr<Backend> photo::findGraphicsCard() {
    static id<MTLCommandQueue> queue;
    @autoreleasepool {
        if (!queue) queue = [MTLCreateSystemDefaultDevice() newCommandQueue];
        return queue ? metalBackend((__bridge void*)queue) : nullptr;
    }
}
