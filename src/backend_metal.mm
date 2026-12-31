#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>

#include "backend.h"

#if !__has_feature(objc_arc)
#error "build this file with -fobjc-arc"
#endif

// The runtime calls behind @autoreleasepool. Hosts render on threads without a
// pool, where every command buffer of every frame would stay in memory.
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void*);

namespace {

NSString* const kPrefix = @R"(
#include <metal_stdlib>
using namespace metal;
#define GLOBAL device
#define PARAMS constant Params*
#define PASS constant Pass*
#define FN static inline
#define F4 float4
#define SQRT sqrt
#define EXP exp
#define LOG2 log2
#define LOG10 log10
#define EXP2 exp2
#define EXP10 exp10
#define POW pow
#define SIN sin
#define COS cos
#define FABS fabs
#define FLOOR floor
#define FMIN fmin
#define FMAX fmax
#define ENTRY(n) kernel void k_##n(device const float4* a [[buffer(0)]], device const float4* b [[buffer(1)]], \
    device const float4* c [[buffer(2)]], device const float4* d [[buffer(3)]], device float4* o [[buffer(4)]], \
    constant Params* P [[buffer(5)]], constant Pass* q [[buffer(6)]], constant int& top [[buffer(7)]], uint2 id [[thread_position_in_grid]]) { \
    px_##n(a, b, c, d, o, P, q, int(id.x), top + int(id.y)); }
)";

class MetalBackend : public Backend {
public:
    explicit MetalBackend(id<MTLCommandQueue> q) : queue_(q), device_(q.device) {
        MTLCompileOptions* opt = [MTLCompileOptions new];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        opt.fastMathEnabled = NO;      // the NaN and infinity guards must survive
#pragma clang diagnostic pop
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
        if (@available(macOS 15.0, *)) opt.mathMode = MTLMathModeRelaxed;      // faster, and keeps them too
#endif
        NSError* err = nil;
        NSString* src = [[NSString stringWithFormat:@"#define MAX_MIPS %d%@", MAX_MIPS, kPrefix] stringByAppendingString:[NSString stringWithUTF8String:kKernelSource]];
        id<MTLLibrary> lib = [device_ newLibraryWithSource:src options:opt error:&err];
        if (!lib) throw GpuError(std::string("Metal: build failed\n") + err.localizedDescription.UTF8String);
        for (int i = 0; i < K_COUNT; i++) {
            id<MTLFunction> f = [lib newFunctionWithName:[NSString stringWithUTF8String:kKernelNames[i]]];
            pso_[i] = f ? [device_ newComputePipelineStateWithFunction:f error:&err] : nil;
            if (!pso_[i]) throw GpuError(std::string("Metal: no pipeline for ") + kKernelNames[i]);
        }
        dummy_ = [device_ newBufferWithLength:64 options:MTLResourceStorageModePrivate];
    }
    const char* name() const override { return "Metal"; }
    Buf alloc(size_t bytes) override {
        id<MTLBuffer> b = [device_ newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        if (!b) throw GpuError("Metal: allocate buffer failed");
        return (__bridge_retained void*)b;
    }
    void release(Buf b) override { id<MTLBuffer> x = (__bridge_transfer id<MTLBuffer>)b; (void)x; }
    void upload(Buf dst, const void* src, size_t n) override {
        @autoreleasepool {
        // through a staging copy: earlier frames may still be reading dst
        id<MTLBuffer> s = [device_ newBufferWithBytes:src length:n options:MTLResourceStorageModeShared];
        if (!s) throw GpuError("Metal: upload failed");
        id<MTLCommandBuffer> cb = [queue_ commandBuffer];
        id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
        [e copyFromBuffer:s sourceOffset:0 toBuffer:(__bridge id<MTLBuffer>)dst destinationOffset:0 size:n];
        [e endEncoding];
        [cb commit];
        }
    }
    void download(void* dst, Buf src, size_t n) override {
        @autoreleasepool {
        id<MTLBuffer> t = [device_ newBufferWithLength:n options:MTLResourceStorageModeShared];
        if (!t) throw GpuError("Metal: download failed");
        id<MTLCommandBuffer> cb = [queue_ commandBuffer];
        id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
        [e copyFromBuffer:(__bridge id<MTLBuffer>)src sourceOffset:0 toBuffer:t destinationOffset:0 size:n];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status == MTLCommandBufferStatusError || failed_->exchange(false)) throw GpuError("Metal: a frame failed on the GPU");
        memcpy(dst, t.contents, n);
        }
    }
    void begin(const Params& p) override {
        if (failed_->exchange(false)) throw GpuError("Metal: the frame before failed on the graphics card");
        pool_ = objc_autoreleasePoolPush();
        cb_ = [queue_ commandBuffer];
        if (!cb_) throw GpuError("Metal: no command buffer");
        params_ = [device_ newBufferWithBytes:&p length:sizeof p options:MTLResourceStorageModeShared];
    }
    void run(Kernel k, const Buf in[4], Buf out, const Pass& q) override {
        const int rows = bandRows(k, q);
        for (int y = 0; y < q.h && !stopped(); y += rows) {
            id<MTLComputeCommandEncoder> e = [cb_ computeCommandEncoder];
            [e setComputePipelineState:pso_[k]];
            for (NSUInteger i = 0; i < 4; i++) [e setBuffer:in[i] ? (__bridge id<MTLBuffer>)in[i] : dummy_ offset:0 atIndex:i];
            [e setBuffer:(__bridge id<MTLBuffer>)out offset:0 atIndex:4];
            [e setBuffer:params_ offset:0 atIndex:5];
            [e setBytes:&q length:sizeof q atIndex:6];
            [e setBytes:&y length:sizeof y atIndex:7];
            NSUInteger tw = pso_[k].threadExecutionWidth, th = pso_[k].maxTotalThreadsPerThreadgroup / tw;
            [e dispatchThreads:MTLSizeMake(NSUInteger(q.w), NSUInteger(std::min(rows, q.h - y)), 1) threadsPerThreadgroup:MTLSizeMake(tw, th, 1)];
            [e endEncoding];
            if (rows < q.h) {                   // each band on its own
                watch(cb_);
                [cb_ commit];
                cb_ = [queue_ commandBuffer];
                if (!cb_) throw GpuError("Metal: no command buffer");
            }
        }
    }
    void copyImage(Buf dst, int ds, Buf src, int ss, int w, int h) override {
        id<MTLBlitCommandEncoder> e = [cb_ blitCommandEncoder];
        for (int y = 0; y < h; y++)
            [e copyFromBuffer:(__bridge id<MTLBuffer>)src sourceOffset:NSUInteger(y) * ss * 16
                     toBuffer:(__bridge id<MTLBuffer>)dst destinationOffset:NSUInteger(y) * ds * 16 size:NSUInteger(w) * 16];
        [e endEncoding];
    }
    void end() override {
        watch(cb_);
        [cb_ commit];
        cb_ = nil;
        params_ = nil;
        objc_autoreleasePoolPop(pool_);
    }

private:
    void watch(id<MTLCommandBuffer> cb) {
        auto failed = failed_;
        [cb addCompletedHandler:^(id<MTLCommandBuffer> done) { if (done.status == MTLCommandBufferStatusError) *failed = true; }];
    }
    id<MTLCommandQueue> queue_;
    id<MTLDevice> device_;
    id<MTLComputePipelineState> pso_[K_COUNT];
    id<MTLCommandBuffer> cb_;
    id<MTLBuffer> params_, dummy_;
    void* pool_ = nullptr;
    std::shared_ptr<std::atomic<bool>> failed_ = std::make_shared<std::atomic<bool>>(false);
};

}  // namespace

std::shared_ptr<Backend> metalBackend(void* queue) {
    static std::mutex m;
    static auto& cache = *new std::map<void*, std::shared_ptr<Backend>>;
    std::lock_guard<std::mutex> g(m);
    @autoreleasepool {
        auto& b = cache[queue];
        if (!b) b = std::make_shared<MetalBackend>((__bridge id<MTLCommandQueue>)queue);
        return b;
    }
}
