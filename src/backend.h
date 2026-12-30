#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

#include "shared.h"

enum Kernel { K_PREP, K_DOWN, K_BOKEH, K_ABERR, K_UP, K_BRIGHT, K_STREAK, K_TINT, K_GHOST, K_FINAL, K_SHRINK, K_LOAD, K_STORE, K_MERGE, K_SCALE, K_CROWD, K_COC, K_PEAK, K_PLACE, K_SEEK, K_COUNT };
extern const char* const kKernelNames[K_COUNT];   // "k_prep", ...
extern const char* const kKernelSource;           // shared.h + kernels.cl

// A device buffer: a pointer, cl_mem, CUdeviceptr or MTLBuffer.
using Buf = void*;

struct GpuError : std::runtime_error { using std::runtime_error::runtime_error; };

// One queue on one device. Work runs in the order it is submitted. A Backend is
// used by one thread at a time; the owner holds `lock` while encoding.
class Backend {
public:
    virtual ~Backend() = default;
    virtual const char* name() const = 0;
    virtual Buf alloc(size_t bytes) = 0;
    virtual void release(Buf b) = 0;
    virtual void upload(Buf dst, const void* src, size_t bytes) = 0;    // copies before returning
    virtual void download(void* dst, Buf src, size_t bytes) = 0;        // waits for earlier work
    virtual void begin(const Params& p) = 0;                            // copies p
    virtual void run(Kernel k, const Buf in[4], Buf out, const Pass& q) = 0;
    virtual void copyImage(Buf dst, int dstStride, Buf src, int srcStride, int w, int h) = 0;  // strides in pixels
    virtual void end() = 0;                                             // submit
};

std::shared_ptr<Backend> makeCpuBackend();
// These return the cached backend for a host queue, and throw GpuError on failure.
std::shared_ptr<Backend> openclBackend(void* queue);
std::shared_ptr<Backend> cudaBackend(void* stream);
std::shared_ptr<Backend> metalBackend(void* queue);
