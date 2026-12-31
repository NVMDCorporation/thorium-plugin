#pragma once
#include <atomic>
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

    // Systems stop a graphics card that is busy with one piece of work for seconds.
    // Above 0, large pictures are handed to it in bands of about this many pixels.
    size_t band = 0;
    // When this turns true the rest of the work is skipped and the picture is of no use.
    const std::atomic<bool>* stop = nullptr;

protected:
    bool stopped() const { return stop && stop->load(std::memory_order_relaxed); }
    int bandRows(Kernel k, const Pass& q) const {
        const size_t most = k == K_BOKEH ? band : 8 * band;             // by far the slowest one
        if (!band || size_t(q.w) * size_t(q.h) <= most) return q.h;
        const size_t rows = most / size_t(q.w);
        return rows > 16 ? int(rows) : 16;
    }
};

std::shared_ptr<Backend> makeCpuBackend();
// These return the cached backend for a host queue, and throw GpuError on failure.
std::shared_ptr<Backend> openclBackend(void* queue);
std::shared_ptr<Backend> cudaBackend(void* stream);
std::shared_ptr<Backend> metalBackend(void* queue);
