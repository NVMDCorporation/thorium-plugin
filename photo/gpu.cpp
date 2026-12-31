// Picks the best OpenCL graphics card.
#define CL_TARGET_OPENCL_VERSION 120
#include "gpu.h"

#include <CL/cl.h>

#include <cstdlib>
#include <vector>

#include "dynlib.h"
#include "log.h"

std::shared_ptr<Backend> photo::findGraphicsCard() {
#ifdef _WIN32
    void* l = openLibrary("OpenCL.dll");
#else
    void* l = openLibrary("libOpenCL.so.1");
#endif
    const char* wish = std::getenv("THORIUM_DEVICE");       // "cpu", or "any" for tests without a card
    if (!l || (wish && std::string(wish) == "cpu")) return nullptr;
#define GET(f) auto f##_ = reinterpret_cast<decltype(&::f)>(findSymbol(l, #f)); if (!f##_) return nullptr
    GET(clGetPlatformIDs); GET(clGetDeviceIDs); GET(clGetDeviceInfo); GET(clCreateContext); GET(clCreateCommandQueue);
#undef GET
    cl_uint n = 0;
    if (clGetPlatformIDs_(0, nullptr, &n) || !n) return nullptr;
    std::vector<cl_platform_id> platforms(n);
    clGetPlatformIDs_(n, platforms.data(), nullptr);
    cl_device_id best = nullptr;
    cl_ulong most = 0;
    for (auto p : platforms) {
        cl_uint k = 0;
        const cl_device_type kind = wish ? CL_DEVICE_TYPE_ALL : CL_DEVICE_TYPE_GPU;
        if (clGetDeviceIDs_(p, kind, 0, nullptr, &k) || !k) continue;
        std::vector<cl_device_id> devices(k);
        clGetDeviceIDs_(p, kind, k, devices.data(), nullptr);
        for (auto d : devices) {
            cl_ulong memory = 0;
            cl_bool shared = CL_FALSE;
            clGetDeviceInfo_(d, CL_DEVICE_GLOBAL_MEM_SIZE, sizeof memory, &memory, nullptr);
            clGetDeviceInfo_(d, CL_DEVICE_HOST_UNIFIED_MEMORY, sizeof shared, &shared, nullptr);
            // one with memory of its own beats the one inside the processor, however much that may use
            const cl_ulong rank = memory / (shared ? 64 : 1) + 1;
            if (rank > most) { most = rank; best = d; }
        }
    }
    if (!best) return nullptr;
    char name[128] = "";
    clGetDeviceInfo_(best, CL_DEVICE_NAME, sizeof name - 1, name, nullptr);
    logLine(std::string("Graphics card: ") + name);
    cl_int e;
    cl_context c = clCreateContext_(nullptr, 1, &best, nullptr, nullptr, &e);
    if (e) return nullptr;
    cl_command_queue q = clCreateCommandQueue_(c, best, 0, &e);
    return e ? nullptr : openclBackend(q);
}
