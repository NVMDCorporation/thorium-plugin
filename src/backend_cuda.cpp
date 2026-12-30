#include "backend.h"

#if defined(__APPLE__) || !defined(HAVE_CUDA_PTX)
std::shared_ptr<Backend> cudaBackend(void*) { throw GpuError("this build has no CUDA support"); }
#else

#include <map>
#include <mutex>
#include <utility>

#include "dynlib.h"

extern const char* const kCudaPtx;

namespace {

// The few driver entry points we need, declared here so the build does not
// depend on the CUDA toolkit headers.
#ifdef _WIN32
#define CUAPI __stdcall
#else
#define CUAPI
#endif
using CUdeviceptr = unsigned long long;
using Handle = void*;
struct Copy2D {               // CUDA_MEMCPY2D
    size_t srcXInBytes, srcY; unsigned srcMemoryType; const void* srcHost; CUdeviceptr srcDevice; Handle srcArray; size_t srcPitch;
    size_t dstXInBytes, dstY; unsigned dstMemoryType; void* dstHost; CUdeviceptr dstDevice; Handle dstArray; size_t dstPitch;
    size_t WidthInBytes, Height;
};

struct Cu {
    int(CUAPI* ctxGetCurrent)(Handle*) = nullptr;
    int(CUAPI* moduleLoadData)(Handle*, const void*) = nullptr;
    int(CUAPI* moduleGetFunction)(Handle*, Handle, const char*) = nullptr;
    int(CUAPI* memAlloc)(CUdeviceptr*, size_t) = nullptr;
    int(CUAPI* memFree)(CUdeviceptr) = nullptr;
    int(CUAPI* copyHtoD)(CUdeviceptr, const void*, size_t) = nullptr;
    int(CUAPI* copyDtoH)(void*, CUdeviceptr, size_t) = nullptr;
    int(CUAPI* copy2D)(const Copy2D*, Handle) = nullptr;
    int(CUAPI* sync)(Handle) = nullptr;
    int(CUAPI* launch)(Handle, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, Handle, void**, void**) = nullptr;
    bool ok = false;
    Cu() {
#ifdef _WIN32
        void* lib = openLibrary("nvcuda.dll");
#else
        void* lib = openLibrary("libcuda.so.1");
#endif
        if (!lib) return;
        ok = true;
        auto get = [&](auto& f, const char* n) {
            f = reinterpret_cast<std::decay_t<decltype(f)>>(findSymbol(lib, n));
            ok = ok && f;
        };
        get(ctxGetCurrent, "cuCtxGetCurrent");
        get(moduleLoadData, "cuModuleLoadData");
        get(moduleGetFunction, "cuModuleGetFunction");
        get(memAlloc, "cuMemAlloc_v2");
        get(memFree, "cuMemFree_v2");
        get(copyHtoD, "cuMemcpyHtoD_v2");
        get(copyDtoH, "cuMemcpyDtoH_v2");
        get(copy2D, "cuMemcpy2DAsync_v2");
        get(sync, "cuStreamSynchronize");
        get(launch, "cuLaunchKernel");
    }
};
const Cu& cu() { static Cu c; return c; }

void check(int e, const char* what) {
    if (e) throw GpuError(std::string("CUDA: ") + what + " failed (" + std::to_string(e) + ")");
}
CUdeviceptr ptr(Buf b) { return reinterpret_cast<CUdeviceptr>(b); }

class CudaBackend : public Backend {
public:
    explicit CudaBackend(Handle stream) : stream_(stream) {
        check(cu().moduleLoadData(&module_, kCudaPtx), "load kernels");
        for (int i = 0; i < K_COUNT; i++) check(cu().moduleGetFunction(&fn_[i], module_, kKernelNames[i]), kKernelNames[i]);
    }
    const char* name() const override { return "CUDA"; }
    Buf alloc(size_t bytes) override {
        CUdeviceptr p = 0;
        check(cu().memAlloc(&p, bytes), "allocate buffer");
        return reinterpret_cast<Buf>(p);
    }
    void release(Buf b) override {
        cu().sync(stream_);            // queued work may still use it
        cu().memFree(ptr(b));
    }
    void upload(Buf dst, const void* src, size_t n) override {
        check(cu().sync(stream_), "sync");
        check(cu().copyHtoD(ptr(dst), src, n), "upload");
    }
    void download(void* dst, Buf src, size_t n) override {
        check(cu().sync(stream_), "sync");
        check(cu().copyDtoH(dst, ptr(src), n), "download");
    }
    void begin(const Params& p) override { params_ = p; }
    void run(Kernel k, const Buf in[4], Buf out, const Pass& q) override {
        CUdeviceptr a[5] = {ptr(in[0]), ptr(in[1]), ptr(in[2]), ptr(in[3]), ptr(out)};
        void* args[7] = {&a[0], &a[1], &a[2], &a[3], &a[4], &params_, const_cast<Pass*>(&q)};
        check(cu().launch(fn_[k], unsigned(q.w + 15) / 16, unsigned(q.h + 15) / 16, 1, 16, 16, 1, 0, stream_, args, nullptr), kKernelNames[k]);
    }
    void copyImage(Buf dst, int ds, Buf src, int ss, int w, int h) override {
        Copy2D c{};
        c.srcMemoryType = c.dstMemoryType = 2;      // device
        c.srcDevice = ptr(src); c.srcPitch = size_t(ss) * 16;
        c.dstDevice = ptr(dst); c.dstPitch = size_t(ds) * 16;
        c.WidthInBytes = size_t(w) * 16; c.Height = size_t(h);
        check(cu().copy2D(&c, stream_), "copy");
    }
    void end() override {}

private:
    Handle stream_, module_ = nullptr, fn_[K_COUNT] = {};
    Params params_{};
};

}  // namespace

std::shared_ptr<Backend> cudaBackend(void* stream) {
    // 4 KB is the limit for kernel arguments
    static_assert(sizeof(Params) + sizeof(Pass) + 5 * 8 + 16 <= 4096, "too many kernel parameters for CUDA");
    if (!cu().ok) throw GpuError("the NVIDIA driver was not found");
    Handle ctx = nullptr;
    check(cu().ctxGetCurrent(&ctx), "current context");
    if (!ctx) throw GpuError("CUDA: no current context");
    static std::mutex m;
    static auto& cache = *new std::map<std::pair<Handle, Handle>, std::shared_ptr<Backend>>;
    std::lock_guard<std::mutex> g(m);
    auto& b = cache[{ctx, stream}];
    if (!b) b = std::make_shared<CudaBackend>(stream);
    return b;
}
#endif
