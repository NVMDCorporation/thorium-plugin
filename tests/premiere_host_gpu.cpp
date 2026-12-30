#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "PrSDKGPUDeviceSuite.h"
#include "PrSDKGPUFilter.h"
#include "PrSDKPPixSuite.h"
#include "PrSDKVideoSegmentSuite.h"
#include "SPBasic.h"

#include "premiere_host.h"

namespace {

GpuRun* gRun;
GpuHost* gDevice;
int gAcquired = 0, gLive = 0;
constexpr int kRowExtra = 7;                    // pixels of padding after each row

struct Picture { void* data; int w, h; bool half; };
Picture& pic(PPixHand p) { return *reinterpret_cast<Picture*>(p); }
int pixel(bool half) { return half ? 8 : 16; }

uint16_t toHalf(float f) {                      // ordinary values only
    uint32_t b; std::memcpy(&b, &f, 4);
    const int e = int((b >> 23) & 255) - 112;
    return e <= 0 ? 0 : uint16_t(((b >> 16) & 0x8000) | (uint32_t(e) << 10) | ((b >> 13) & 0x3FF));
}
float fromHalf(uint16_t q) {
    const float m = std::ldexp(float((q & 0x3FF) | (q & 0x7C00 ? 0x400 : 0)), std::max(1, (q >> 10) & 31) - 25);
    return q & 0x8000 ? -m : m;
}
PPixHand newPicture(int w, int h, bool half, const std::vector<float>* from) {
    const size_t row = size_t(w + kRowExtra) * size_t(pixel(half));
    std::vector<uint8_t> raw(row * size_t(h));
    if (from)
        for (int y = 0; y < h; y++)
            for (int i = 0; i < w * 4; i++) {
                const float f = (*from)[size_t(y) * w * 4 + i];
                const uint16_t q = toHalf(f);
                if (half) std::memcpy(&raw[size_t(y) * row + size_t(i) * 2], &q, 2);
                else std::memcpy(&raw[size_t(y) * row + size_t(i) * 4], &f, 4);
            }
    gLive++;
    return reinterpret_cast<PPixHand>(new Picture{gDevice->make(raw.data(), raw.size()), w, h, half});
}

PrSDKGPUDeviceSuite gpuSuite() {
    PrSDKGPUDeviceSuite s{};
    s.GetDeviceInfo = [](csSDK_uint32 version, csSDK_uint32 index, PrGPUDeviceInfo* d) -> prSuiteError {
        check(version == kPrSDKGPUDeviceSuiteVersion && index == 5, "device question");
        d->outDeviceFramework = PrGPUDeviceFramework(gRun->framework);
        d->outMeetsMinimumRequirementsForAcceleration = 1;
        d->outCommandQueueHandle = gDevice->queue;
        return suiteError_NoError;
    };
    s.PurgeDeviceMemory = [](csSDK_uint32, size_t, size_t* n) -> prSuiteError { *n = 0; return suiteError_NoError; };
    s.CreateGPUPPix = [](csSDK_uint32 index, PrPixelFormat f, int w, int h, int, int, prFieldType, PPixHand* out) -> prSuiteError {
        check(index == 5 && w == gRun->w && h == gRun->h, "result picture");
        *out = newPicture(w, h, f == PrPixelFormat_GPU_BGRA_4444_16f, nullptr);
        return suiteError_NoError;
    };
    s.GetGPUPPixData = [](PPixHand p, void** d) -> prSuiteError { *d = pic(p).data; return suiteError_NoError; };
    return s;
}
PrSDKPPixSuite ppixSuite() {
    PrSDKPPixSuite s{};
    s.Dispose = [](PPixHand p) -> prSuiteError { delete &pic(p); gLive--; return suiteError_NoError; };
    s.GetBounds = [](PPixHand p, prRect* r) -> prSuiteError { r->left = r->top = 0; r->right = pic(p).w; r->bottom = pic(p).h; return suiteError_NoError; };
    s.GetRowBytes = [](PPixHand p, csSDK_int32* n) -> prSuiteError { *n = (pic(p).w + kRowExtra) * pixel(pic(p).half); return suiteError_NoError; };
    s.GetPixelAspectRatio = [](PPixHand, csSDK_uint32* n, csSDK_uint32* d) -> prSuiteError { *n = *d = 1; return suiteError_NoError; };
    s.GetPixelFormat = [](PPixHand p, PrPixelFormat* f) -> prSuiteError {
        *f = pic(p).half ? PrPixelFormat_GPU_BGRA_4444_16f : PrPixelFormat_GPU_BGRA_4444_32f;
        return suiteError_NoError;
    };
    return s;
}
PrSDKVideoSegmentSuite segmentSuite() {
    PrSDKVideoSegmentSuite s{};
    s.GetParam = [](csSDK_int32 node, csSDK_int32 index, PrTime, PrParam* p) -> prSuiteError {
        check(node == 9, "control question");
        std::vector<Saved> list;
        for (auto& v : gRun->saved)
            if ((!gRun->dropGroups || (v.type != panel::GROUP && v.type != panel::GROUP_END)) && (!gRun->dropArt || v.type != panel::ART)) list.push_back(v);
        if (index < 0 || index >= int(list.size())) return suiteError_InvalidParms;
        const Saved& v = list[size_t(index)];
        switch (v.type) {
        case panel::SLIDER: case panel::HIDDEN: p->mType = kPrParamType_Float64; p->mFloat64 = v.x; break;
        case panel::CHECK: p->mType = kPrParamType_Bool; p->mBool = v.x > 0.5; break;
        case panel::MENU: case panel::PROBE: p->mType = kPrParamType_Int32; p->mInt32 = int(v.x) + gRun->menusFrom; break;
        case panel::POINT: p->mType = kPrParamType_Point; p->mPoint.x = v.x; p->mPoint.y = v.y; break;
        default: return suiteError_InvalidParms;
        }
        return suiteError_NoError;
    };
    return s;
}

SPErr acquire(const char* name, int version, const void** out) {
    static const PrSDKGPUDeviceSuite g = gpuSuite();
    static const PrSDKPPixSuite p = ppixSuite();
    static const PrSDKVideoSegmentSuite v = segmentSuite();
    const std::string n = name;
    *out = nullptr;
    if (n == kPrSDKGPUDeviceSuite && version == 2) *out = &g;
    if (n == kPrSDKPPixSuite && version == 1) *out = &p;
    if (n == kPrSDKVideoSegmentSuite && version == 4) *out = &v;
    if (!*out) return 1;
    gAcquired++;
    return 0;
}

}  // namespace

void runGpu(void* entry, GpuHost& device, GpuRun& run) {
    gRun = &run; gDevice = &device; gAcquired = 0; gLive = 0;
    static SPBasicSuite basic{};
    basic.AcquireSuite = acquire;
    basic.ReleaseSuite = [](const char*, int) -> SPErr { gAcquired--; return 0; };
    static PlugUtilFuncs util{};
    util.getSPBasicSuite = []() -> SPBasicSuite* { return &basic; };
    static piSuites suites{};
    suites.utilFuncs = &util;
    auto start = reinterpret_cast<PrGPUFilterEntry>(entry);
    PrGPUFilter f{};
    PrGPUFilterInfo info;
    std::memset(&info, 0x5a, sizeof info);
    csSDK_int32 index = 0;
    check(start(PrSDKGPUFilterInterfaceVersion, &index, 1, &suites, &f, &info) == suiteError_NoError && index == 0, "graphics entry point");
    check(info.outInterfaceVersion == PrSDKGPUFilterInterfaceVersion, "interface version");
    const PrSDKString none{};
    check(std::memcmp(&info.outMatchName, &none, sizeof none) == 0, "the graphics half leaves its name to the PiPL");
    csSDK_int32 second = 1;
    check(PrSuiteErrorFailed(start(PrSDKGPUFilterInterfaceVersion, &second, 1, &suites, &f, &info)), "there is one effect");

    PrGPUFilterInstance inst{};
    inst.piSuites = &suites; inst.inDeviceIndex = 5; inst.inNodeID = 9;
    run.created = f.CreateInstance(&inst) == suiteError_NoError;
    if (run.created) {
        PrGPUFilterRenderParams r{};
        r.inRenderTicksPerFrame = 1000; r.inClipTime = 5000; r.inSequenceTime = 905000;
        r.inQuality = run.draft ? kPrRenderQuality_Low : kPrRenderQuality_Max;
        r.inDownsampleFactorX = r.inDownsampleFactorY = run.draft ? 0.5f : 1;
        r.inRenderWidth = csSDK_uint32(run.w); r.inRenderHeight = csSDK_uint32(run.h); r.inRenderPARNum = r.inRenderPARDen = 1;
        std::vector<PPixHand> in{newPicture(run.w, run.h, run.half, &run.frames[0])};
        PrGPUFilterFrameDependency d{};
        for (csSDK_int32 q = 0; q < 20 && f.GetFrameDependencies(&inst, &r, &q, &d) == suiteError_NoError;) {
            run.asked++;
            check(q == run.asked, "the question number moves on");
            check(d.outDependencyType == PrGPUDependency_InputFrame && d.outTrackID == 0 && d.outSequenceTime == 905000 - run.asked * 1000, "earlier frame time");
            in.push_back(newPicture(run.w, run.h, run.half, &run.frames[size_t(run.asked)]));
        }
        PPixHand out = nullptr;
        check(f.Render(&inst, &r, in.data(), in.size(), &out) == suiteError_NoError && out, "graphics render");
        check(gLive == int(in.size()) + 1, "one new picture");
        if (out) {
            const Picture& p = pic(out);
            check(p.half == run.half, "the result keeps the format");
            const size_t row = size_t(p.w + kRowExtra) * size_t(pixel(p.half));
            std::vector<uint8_t> raw(row * size_t(p.h));
            device.get(raw.data(), static_cast<decltype(device.make(nullptr, 0))>(p.data), raw.size());
            run.out.resize(size_t(p.w) * p.h * 4);
            for (int y = 0; y < p.h; y++)
                for (int i = 0; i < p.w * 4; i++) {
                    float& o = run.out[size_t(y) * p.w * 4 + i];
                    if (p.half) { uint16_t q; std::memcpy(&q, &raw[size_t(y) * row + size_t(i) * 2], 2); o = fromHalf(q); }
                    else std::memcpy(&o, &raw[size_t(y) * row + size_t(i) * 4], 4);
                }
        }
        check(f.DisposeInstance(&inst) == suiteError_NoError && !inst.ioPrivatePluginData, "instance is gone");
    }
    check(gAcquired == 0, "every suite is handed back");
    start(PrSDKGPUFilterInterfaceVersion, &index, 0, &suites, &f, &info);
}
