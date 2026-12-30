// Renders on the graphics card inside Premiere: CUDA and OpenCL on Windows, Metal
// on the Mac. When a card cannot be used, creating the instance fails and
// Premiere calls the processor version in effect.cpp instead.
#include <algorithm>
#include <cmath>
#include <new>
#include <stdexcept>

#include "PrSDKGPUDeviceSuite.h"
#include "PrSDKGPUFilter.h"
#include "PrSDKPPixSuite.h"
#include "PrSDKVideoSegmentSuite.h"
#include "SPBasic.h"

#include "dynlib.h"
#include "frame.h"
#include "plugin.h"

namespace {

struct Suites {
    SPBasicSuite* basic;
    const PrSDKGPUDeviceSuite* gpu = nullptr;
    const PrSDKPPixSuite* ppix = nullptr;
    const PrSDKVideoSegmentSuite* segment = nullptr;
    explicit Suites(piSuitesPtr s) : basic(s->utilFuncs->getSPBasicSuite()) {
        get(gpu, kPrSDKGPUDeviceSuite, kPrSDKGPUDeviceSuiteVersion);
        get(ppix, kPrSDKPPixSuite, kPrSDKPPixSuiteVersion);
        get(segment, kPrSDKVideoSegmentSuite, kSegmentVersion);
    }
    ~Suites() {
        if (gpu) basic->ReleaseSuite(kPrSDKGPUDeviceSuite, kPrSDKGPUDeviceSuiteVersion);
        if (ppix) basic->ReleaseSuite(kPrSDKPPixSuite, kPrSDKPPixSuiteVersion);
        if (segment) basic->ReleaseSuite(kPrSDKVideoSegmentSuite, kSegmentVersion);
    }
    Suites(const Suites&) = delete;
    Suites& operator=(const Suites&) = delete;
    bool complete() const { return gpu && ppix && segment; }

private:
    static constexpr int kSegmentVersion = kPrSDKVideoSegmentSuiteVersion4;    // has all we use, and older hosts have it
    template <class T> void get(const T*& out, const char* name, int version) {
        const void* p = nullptr;
        if (!basic->AcquireSuite(name, version, &p)) out = static_cast<const T*>(p);
    }
};

void need(prSuiteError e, const char* what) {
    if (PrSuiteErrorFailed(e)) throw std::runtime_error(std::string("Premiere could not provide ") + what);
}

double number(const PrParam& p) {
    switch (p.mType) {
    case kPrParamType_Int8: return p.mInt8;
    case kPrParamType_Int16: return p.mInt16;
    case kPrParamType_Int32: return p.mInt32;
    case kPrParamType_Int64: return double(p.mInt64);
    case kPrParamType_Float32: return p.mFloat32;
    case kPrParamType_Float64: return p.mFloat64;
    case kPrParamType_Bool: return p.mBool ? 1 : 0;
    default: throw std::runtime_error("a control has an unexpected type");
    }
}

// Makes the host's CUDA context the current one, for as long as this lives.
class CudaContext {
public:
    explicit CudaContext(void* context) {
#ifdef _WIN32
        using Push = int(__stdcall*)(void*);
        using Pop = int(__stdcall*)(void**);
        if (!context) return;
        static void* const lib = openLibrary("nvcuda.dll");
        static const auto push = lib ? reinterpret_cast<Push>(findSymbol(lib, "cuCtxPushCurrent_v2")) : nullptr;
        static const auto pop = lib ? reinterpret_cast<Pop>(findSymbol(lib, "cuCtxPopCurrent_v2")) : nullptr;
        if (push && pop && !push(context)) pop_ = pop;
#else
        (void)context;
#endif
    }
#ifdef _WIN32
    ~CudaContext() { void* old; if (pop_) pop_(&old); }

private:
    int(__stdcall* pop_)(void**) = nullptr;
#else
    ~CudaContext() {}
#endif
public:
    CudaContext(const CudaContext&) = delete;
    CudaContext& operator=(const CudaContext&) = delete;
};

class Instance {
public:
    explicit Instance(const PrGPUFilterInstance& i) : suites_(i.piSuites), device_(i.inDeviceIndex), node_(i.inNodeID) {
        if (!suites_.complete()) throw std::runtime_error("this Premiere version lacks something the plugin needs");
        PrGPUDeviceInfo d = {};
        need(suites_.gpu->GetDeviceInfo(kPrSDKGPUDeviceSuiteVersion, device_, &d), "the graphics card");
        if (!d.outMeetsMinimumRequirementsForAcceleration) throw std::runtime_error("the graphics card is too small");
        if (d.outDeviceFramework == PrGPUDeviceFramework_CUDA) cuda_ = d.outContextHandle;
        const CudaContext current(cuda_);
        switch (d.outDeviceFramework) {
        case PrGPUDeviceFramework_CUDA: backend_ = cudaBackend(d.outCommandQueueHandle); break;
        case PrGPUDeviceFramework_OpenCL: backend_ = openclBackend(d.outCommandQueueHandle); break;
        case PrGPUDeviceFramework_Metal: backend_ = metalBackend(d.outCommandQueueHandle); break;
        default: throw std::runtime_error("this kind of graphics acceleration is not supported yet");
        }
        // the probe menu is on its second entry
        const int probe = panel::indexOf("probe");
        double p = probeValue(probe);
        if (p != 1 && p != 2) {                 // the drawing holds no value, so a host may leave it out here
            skipArt_ = true;
            p = probeValue(probe);
        }
        if (p != 1 && p != 2) throw std::runtime_error("the controls are numbered in an unexpected way");
        firstEntry_ = p - 1;
    }

    panel::Look look(const PrGPUFilterRenderParams& r) const {
        auto& list = panel::controls();
        panel::Values v = panel::defaults();
        for (size_t i = 0; i < list.size(); i++) {
            const panel::Type t = list[i].type;
            if (t == panel::SLIDER || t == panel::HIDDEN || t == panel::CHECK) v[i].x = number(param(int(i), r.inClipTime));
            else if (t == panel::MENU) v[i].x = number(param(int(i), r.inClipTime)) - firstEntry_;
            else if (t == panel::POINT) {
                const PrParam p = param(int(i), r.inClipTime);
                if (p.mType != kPrParamType_Point) throw std::runtime_error("a point has an unexpected type");
                v[i] = {p.mPoint.x, 1 - p.mPoint.y};            // 0..1 from the top left
            }
        }
        return panel::look(v);
    }

    // One earlier frame per question, as many as the depth map uses.
    bool dependency(const PrGPUFilterRenderParams& r, int index, PrGPUFilterFrameDependency& d) const {
        const PrTime back = PrTime(index + 1) * r.inRenderTicksPerFrame;
        if (index >= kEarlierFrames || r.inClipTime < back) return false;
        const panel::Look l = look(r);
        if (!l.depth || l.smoothing <= 0) return false;
        d.outDependencyType = PrGPUDependency_InputFrame;
        d.outTrackID = 0;
        d.outSequenceTime = r.inSequenceTime - back;
        return true;
    }

    void render(const PrGPUFilterRenderParams& r, const PPixHand* frames, size_t count, PPixHand* out) const {
        if (!count || !frames[0]) throw std::runtime_error("there is no picture");
        const CudaContext current(cuda_);
        int w, h;
        const HostPicture src = picture(frames[0], w, h);
        // a new frame, because the host may still need the input for later frames
        csSDK_uint32 parN = 1, parD = 1;
        PrPixelFormat format;
        need(suites_.ppix->GetPixelAspectRatio(frames[0], &parN, &parD), "the pixel shape");
        need(suites_.ppix->GetPixelFormat(frames[0], &format), "the pixel format");
        PPixHand made = nullptr;
        need(suites_.gpu->CreateGPUPPix(device_, format, w, h, int(parN), int(parD), r.inRenderFieldType, &made), "memory for the result");
        try {
            int dw, dh;
            const HostPicture dst = picture(made, dw, dh);
            const auto earlier = [&](int back, HostPicture& p) {
                if (size_t(back) >= count || !frames[back]) return false;
                int pw, ph;
                p = picture(frames[back], pw, ph);
                return pw == w && ph == h;
            };
            const panel::Look l = look(r);
            try {
                renderFrame(backend_, l, w, h, src, dst, earlier, this, double(r.inClipTime) / double(std::max<PrTime>(r.inRenderTicksPerFrame, 1)));
            } catch (const GpuError&) {
                // the likely cause is a full card, and the host can free memory it only keeps for speed
                size_t freed = 0;
                suites_.gpu->PurgeDeviceMemory(device_, size_t(w) * size_t(h) * 16 * 20, &freed);
                if (!freed) throw;
                renderFrame(backend_, l, w, h, src, dst, earlier, this, double(r.inClipTime) / double(std::max<PrTime>(r.inRenderTicksPerFrame, 1)));
            }
        } catch (...) {
            suites_.ppix->Dispose(made);
            throw;
        }
        *out = made;
    }

private:
    double probeValue(int probe) const {
        try {
            return number(param(probe, 0));
        } catch (const std::exception&) {
            return -1;
        }
    }
    PrParam param(int index, PrTime t) const {
        static const int art = panel::indexOf("filterArt");
        PrParam p = {};
        if (skipArt_ && index > art) index--;
        need(suites_.segment->GetParam(node_, index, t, &p), "a control");
        return p;
    }
    HostPicture picture(PPixHand f, int& w, int& h) const {
        HostPicture p;
        PrPixelFormat format;
        prRect b = {};
        csSDK_int32 rowBytes = 0;
        need(suites_.ppix->GetPixelFormat(f, &format), "the pixel format");
        need(suites_.ppix->GetBounds(f, &b), "the picture size");
        need(suites_.ppix->GetRowBytes(f, &rowBytes), "the row size");
        need(suites_.gpu->GetGPUPPixData(f, &p.buf), "the picture");
        p.half = format == PrPixelFormat_GPU_BGRA_4444_16f;
        if (!p.half && format != PrPixelFormat_GPU_BGRA_4444_32f) throw std::runtime_error("unexpected pixel format");
        const int pixel = p.half ? 8 : 16;
        w = b.right - b.left; h = b.bottom - b.top;
        if (!p.buf || w <= 0 || h <= 0 || rowBytes < w * pixel || rowBytes % pixel) throw std::runtime_error("unexpected picture layout");
        p.stride = rowBytes / pixel;
        return p;
    }

    Suites suites_;
    csSDK_uint32 device_;
    csSDK_int32 node_;
    void* cuda_ = nullptr;
    std::shared_ptr<Backend> backend_;
    double firstEntry_ = 0;
    bool skipArt_ = false;
};

// Exceptions must not reach the host.
template <class F> prSuiteError guarded(F f) {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        return suiteError_OutOfMemory;
    } catch (const std::exception& e) {
        report(e.what());
        return suiteError_Fail;
    }
}
const Instance& of(PrGPUFilterInstance* i) { return *static_cast<const Instance*>(i->ioPrivatePluginData); }

prSuiteError create(PrGPUFilterInstance* i) {
    return guarded([&] {
        prepareFolders();
        i->ioPrivatePluginData = new Instance(*i);
        i->outIsRealtime = 0;
        return suiteError_NoError;
    });
}
prSuiteError dispose(PrGPUFilterInstance* i) {
    delete static_cast<Instance*>(i->ioPrivatePluginData);
    i->ioPrivatePluginData = nullptr;
    return suiteError_NoError;
}
prSuiteError dependencies(PrGPUFilterInstance* i, const PrGPUFilterRenderParams* r, csSDK_int32* query, PrGPUFilterFrameDependency* d) {
    return guarded([&]() -> prSuiteError {
        if (!of(i).dependency(*r, *query, *d)) return suiteError_NotImplemented;
        ++*query;
        return suiteError_NoError;
    });
}
prSuiteError precompute(PrGPUFilterInstance*, const PrGPUFilterRenderParams*, csSDK_int32, PPixHand) { return suiteError_NotImplemented; }
prSuiteError render(PrGPUFilterInstance* i, const PrGPUFilterRenderParams* r, const PPixHand* frames, csSDK_size_t count, PPixHand* out) {
    return guarded([&] {
        of(i).render(*r, frames, size_t(count), out);
        return suiteError_NoError;
    });
}

}  // namespace

PLUGIN_EXPORT prSuiteError xGPUFilterEntry(csSDK_uint32, csSDK_int32* index, prBool startup, piSuitesPtr, PrGPUFilter* filter,
                                           PrGPUFilterInfo* info) {
    if (*index != 0) return suiteError_InvalidParms;            // there is only one effect
    if (!startup) return suiteError_NoError;
    return guarded([&]() -> prSuiteError {
        info->outMatchName = PrSDKString();                     // empty: the effect named in this file's PiPL
        info->outInterfaceVersion = PrSDKGPUFilterInterfaceVersion;
        filter->CreateInstance = create;
        filter->DisposeInstance = dispose;
        filter->GetFrameDependencies = dependencies;
        filter->Precompute = precompute;
        filter->Render = render;
        return suiteError_NoError;
    });
}
