#pragma once
// A graphics queue made the way a host would: Metal on the Mac, OpenCL elsewhere.
// queue is null when there is no device.
#include <cstddef>
#include <vector>
#include "backend.h"
#ifdef __APPLE__
struct GpuHost {
    void* queue = nullptr;
    GpuHost();
    void* make(const void* data, size_t n);
    void get(void* out, void* m, size_t n);
    std::shared_ptr<Backend> backend() { return metalBackend(queue); }
};
#else
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include "dynlib.h"
struct GpuHost {
    void* queue = nullptr;
    void* context = nullptr;
    GpuHost() {
#ifdef _WIN32
        void* l = openLibrary("OpenCL.dll");
#else
        void* l = openLibrary("libOpenCL.so.1");
#endif
        if (!l) return;
#define GET(f) auto f##_ = reinterpret_cast<decltype(&::f)>(findSymbol(l, #f))
        GET(clGetPlatformIDs); GET(clGetDeviceIDs); GET(clCreateContext); GET(clCreateCommandQueue);
        GET(clCreateBuffer); GET(clEnqueueReadBuffer); GET(clEnqueueWriteBuffer); GET(clReleaseMemObject);
#undef GET
        cl_platform_id p; cl_device_id d; cl_int e; cl_uint n = 0;
        if (clGetPlatformIDs_(1, &p, &n) || !n || clGetDeviceIDs_(p, CL_DEVICE_TYPE_ALL, 1, &d, nullptr)) return;
        cl_context c = clCreateContext_(nullptr, 1, &d, nullptr, nullptr, &e);
        if (e) return;
        context = c;
        queue = clCreateCommandQueue_(c, d, 0, &e);
        create = clCreateBuffer_; read = clEnqueueReadBuffer_; write = clEnqueueWriteBuffer_; release = clReleaseMemObject_;
    }
    cl_mem make(const void* data, size_t n) {
        cl_int e;
        cl_mem m = create(static_cast<cl_context>(context), CL_MEM_READ_WRITE, n, nullptr, &e);
        if (data) write(static_cast<cl_command_queue>(queue), m, CL_TRUE, 0, n, data, 0, nullptr, nullptr);
        made.push_back(m);
        return m;
    }
    ~GpuHost() { for (cl_mem m : made) release(m); }
    void get(void* out, cl_mem m, size_t n) { read(static_cast<cl_command_queue>(queue), m, CL_TRUE, 0, n, out, 0, nullptr, nullptr); }
    std::shared_ptr<Backend> backend() { return openclBackend(queue); }
    decltype(&::clCreateBuffer) create = nullptr;
    decltype(&::clEnqueueReadBuffer) read = nullptr;
    decltype(&::clEnqueueWriteBuffer) write = nullptr;
    decltype(&::clReleaseMemObject) release = nullptr;
    std::vector<cl_mem> made;
};
#endif
