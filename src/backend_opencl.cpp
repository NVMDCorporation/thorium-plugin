#include "backend.h"

#ifdef __APPLE__
std::shared_ptr<Backend> openclBackend(void*) { throw GpuError("OpenCL is not used on macOS"); }
#else

#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>

#include <algorithm>
#include <map>
#include <mutex>

#include "dynlib.h"

namespace {

#define CL_FUNCS(X) X(clRetainCommandQueue) X(clReleaseCommandQueue) X(clGetCommandQueueInfo) \
    X(clCreateProgramWithSource) X(clBuildProgram) X(clGetProgramBuildInfo) X(clReleaseProgram) \
    X(clCreateKernel) X(clReleaseKernel) X(clSetKernelArg) X(clEnqueueNDRangeKernel) X(clCreateBuffer) \
    X(clReleaseMemObject) X(clEnqueueReadBuffer) X(clEnqueueWriteBuffer) X(clEnqueueCopyBufferRect) \
    X(clFlush) X(clFinish) X(clRetainContext) X(clReleaseContext)

struct Cl {
#define X(f) decltype(&::f) f = nullptr;
    CL_FUNCS(X)
#undef X
    bool ok = false;
    Cl() {
#ifdef _WIN32
        void* lib = openLibrary("OpenCL.dll");
#else
        void* lib = openLibrary("libOpenCL.so.1");
        if (!lib) lib = openLibrary("libOpenCL.so");
#endif
        if (!lib) return;
        ok = true;
#define X(f) f = reinterpret_cast<decltype(f)>(findSymbol(lib, #f)); ok = ok && f;
        CL_FUNCS(X)
#undef X
    }
};
const Cl& cl() { static Cl c; return c; }

void check(cl_int e, const char* what) {
    if (e != CL_SUCCESS) throw GpuError(std::string("OpenCL: ") + what + " failed (" + std::to_string(e) + ")");
}

const char* const kPrefix = R"(
#define GLOBAL __global
#define PARAMS __constant Params*
#define PASS const Pass*
#define FN static inline
#define F4(a, b, c, d) ((float4)((a), (b), (c), (d)))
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
#define ENTRY(n) __kernel void k_##n(__global const float4* a, __global const float4* b, __global const float4* c, \
    __global const float4* d, __global float4* o, __constant Params* P, const Pass q) { \
    px_##n(a, b, c, d, o, P, &q, (int)get_global_id(0), (int)get_global_id(1)); }
)";

class ClBackend : public Backend {
public:
    explicit ClBackend(cl_command_queue q) : queue_(q) {
        const Cl& c = cl();
        cl_device_id dev;
        check(c.clGetCommandQueueInfo(q, CL_QUEUE_CONTEXT, sizeof ctx_, &ctx_, nullptr), "queue context");
        check(c.clGetCommandQueueInfo(q, CL_QUEUE_DEVICE, sizeof dev, &dev, nullptr), "queue device");
        const std::string levels = "#define MAX_MIPS " + std::to_string(MAX_MIPS);
        const char* src[3] = {levels.c_str(), kPrefix, kKernelSource};
        cl_int e;
        program_ = c.clCreateProgramWithSource(ctx_, 3, src, nullptr, &e);
        check(e, "create program");
        // no fast-math: the NaN and infinity guards must survive
        e = c.clBuildProgram(program_, 1, &dev, "-cl-std=CL1.2 -cl-mad-enable", nullptr, nullptr);
        if (e != CL_SUCCESS) {
            std::string log(16384, '\0');
            size_t n = 0;
            c.clGetProgramBuildInfo(program_, dev, CL_PROGRAM_BUILD_LOG, log.size(), &log[0], &n);
            log.resize(n < log.size() ? n : log.size());
            c.clReleaseProgram(program_);
            throw GpuError("OpenCL: build failed\n" + log);
        }
        for (int i = 0; i < K_COUNT; i++) {
            kernels_[i] = c.clCreateKernel(program_, kKernelNames[i], &e);
            check(e, kKernelNames[i]);
        }
        // keep both alive: a freed handle could be reused for a different queue
        c.clRetainContext(ctx_);
        c.clRetainCommandQueue(queue_);
    }
    ~ClBackend() override {
        const Cl& c = cl();
        if (params_) c.clReleaseMemObject(params_);
        for (auto k : kernels_) c.clReleaseKernel(k);
        c.clReleaseProgram(program_);
        c.clReleaseCommandQueue(queue_);
        c.clReleaseContext(ctx_);
    }
    const char* name() const override { return "OpenCL"; }
    Buf alloc(size_t bytes) override {
        cl_int e;
        cl_mem m = cl().clCreateBuffer(ctx_, CL_MEM_READ_WRITE, bytes, nullptr, &e);
        check(e, "allocate buffer");
        return m;
    }
    void release(Buf b) override { cl().clReleaseMemObject(static_cast<cl_mem>(b)); }
    void upload(Buf dst, const void* src, size_t n) override {
        check(cl().clEnqueueWriteBuffer(queue_, static_cast<cl_mem>(dst), CL_TRUE, 0, n, src, 0, nullptr, nullptr), "upload");
    }
    void download(void* dst, Buf src, size_t n) override {
        check(cl().clEnqueueReadBuffer(queue_, static_cast<cl_mem>(src), CL_TRUE, 0, n, dst, 0, nullptr, nullptr), "download");
    }
    void begin(const Params& p) override {
        // a fresh buffer per frame; the driver frees the old one once it is idle
        if (params_) cl().clReleaseMemObject(params_);
        cl_int e;
        params_ = cl().clCreateBuffer(ctx_, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, sizeof p, const_cast<Params*>(&p), &e);
        if (e != CL_SUCCESS) params_ = nullptr;
        check(e, "parameters");
    }
    void run(Kernel k, const Buf in[4], Buf out, const Pass& q) override {
        const Cl& c = cl();
        cl_kernel kn = kernels_[k];
        for (int i = 0; i < 4; i++) {
            cl_mem m = static_cast<cl_mem>(in[i]);
            check(c.clSetKernelArg(kn, cl_uint(i), sizeof m, m ? &m : nullptr), "input");
        }
        cl_mem o = static_cast<cl_mem>(out);
        check(c.clSetKernelArg(kn, 4, sizeof o, &o), "output");
        check(c.clSetKernelArg(kn, 5, sizeof params_, &params_), "parameters");
        check(c.clSetKernelArg(kn, 6, sizeof q, &q), "pass");
        const int rows = bandRows(k, q);
        for (int y = 0; y < q.h && !stopped(); y += rows) {
            const size_t from[2] = {0, size_t(y)}, size[2] = {size_t(q.w), size_t(std::min(rows, q.h - y))};
            check(c.clEnqueueNDRangeKernel(queue_, kn, 2, from, size, nullptr, 0, nullptr, nullptr), kKernelNames[k]);
            if (rows < q.h) check(c.clFinish(queue_), "band");
        }
    }
    void copyImage(Buf dst, int ds, Buf src, int ss, int w, int h) override {
        size_t o[3] = {0, 0, 0}, region[3] = {size_t(w) * 16, size_t(h), 1};
        check(cl().clEnqueueCopyBufferRect(queue_, static_cast<cl_mem>(src), static_cast<cl_mem>(dst), o, o, region,
                                           size_t(ss) * 16, 0, size_t(ds) * 16, 0, 0, nullptr, nullptr), "copy");
    }
    void end() override { check(cl().clFlush(queue_), "flush"); }

private:
    cl_command_queue queue_;
    cl_context ctx_ = nullptr;
    cl_program program_ = nullptr;
    cl_kernel kernels_[K_COUNT] = {};
    cl_mem params_ = nullptr;
};

}  // namespace

std::shared_ptr<Backend> openclBackend(void* queue) {
    if (!cl().ok) throw GpuError("OpenCL is not installed");
    static std::mutex m;
    static auto& cache = *new std::map<void*, std::shared_ptr<Backend>>;   // outlives driver shutdown
    std::lock_guard<std::mutex> g(m);
    auto& b = cache[queue];
    if (!b) b = std::make_shared<ClBackend>(static_cast<cl_command_queue>(queue));
    return b;
}
#endif
