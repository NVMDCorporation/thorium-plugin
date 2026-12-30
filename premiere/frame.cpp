#include "frame.h"

#include <map>

#include "depth.h"
#include "log.h"

namespace {

Workspace& workspaceFor(const std::shared_ptr<Backend>& b) {
    static std::mutex m;
    static auto& all = *new std::map<Backend*, std::unique_ptr<Workspace>>;   // outlives driver shutdown
    std::lock_guard<std::mutex> g(m);
    auto& w = all[b.get()];
    if (!w) w = std::make_unique<Workspace>(b);
    return *w;
}

void convert(Backend& b, Kernel k, Buf from, int fromStride, Buf to, int toStride, bool half, int w, int h) {
    Pass q{};
    q.w = w; q.h = h;
    q.inStride = fromStride; q.outStride = toStride;
    q.step = half;
    Buf in[4] = {from, nullptr, nullptr, nullptr};
    b.begin(Params{});
    b.run(k, in, to, q);
    b.end();
}

}  // namespace

void renderFrame(const std::shared_ptr<Backend>& backend, const panel::Look& look, int w, int h,
                 HostPicture src, HostPicture dst, const Earlier& earlier, const void* clip, double frame) {
    Workspace& ws = workspaceFor(backend);
    std::lock_guard<std::mutex> g(ws.lock);
    Backend& b = *backend;
    const size_t bytes = size_t(w) * h * 16;
    const Image in{ws.get(S_HOSTIN, bytes), w}, out{ws.get(S_HOSTOUT, bytes), w};
    DepthMap map;
    if (look.depth && depth::problem().empty()) try {
        int dw, dh;
        depth::inputSize(w, h, look.settings.draft, dw, dh);
        auto estimate = [&](const HostPicture& p) {
            convert(b, K_LOAD, p.buf, p.stride, in.buf, w, p.half, w, h);
            std::vector<float> small;
            shrinkForDepth(ws, look.settings, w, h, in, dw, dh, 1.0f, small);
            return depth::estimate(small, dw, dh, look.settings.draft, clip, frame);
        };
        std::vector<depth::MapPtr> before;
        for (int k = 1; k <= kEarlierFrames && look.smoothing > 0; k++) {
            HostPicture p;
            if (!earlier || !earlier(k, p)) break;       // start of the clip
            before.push_back(estimate(p));
        }
        depth::MapPtr now = look.settings.draft && clip ? depth::again(clip, frame, dw, dh) : nullptr;
        if (now) convert(b, K_LOAD, src.buf, src.stride, in.buf, w, src.half, w, h);
        else now = estimate(src);                        // last, so `in` ends up holding this frame
        const std::vector<float> z = depth::stabilise(now, before, look.smoothing);
        map.w = map.stride = now->w;
        map.h = now->h;
        map.buf = ws.get(S_DEPTH, z.size() * 4);
        b.upload(map.buf, z.data(), z.size() * 4);
    } catch (const GpuError&) {
        throw;                                           // the host may free memory and try again
    } catch (const std::runtime_error& e) {
        logLine(e.what());                               // a frame without depth beats no frame
        map = DepthMap{};
    }
    if (!map.buf) convert(b, K_LOAD, src.buf, src.stride, in.buf, w, src.half, w, h);
    renderLens(ws, *look.lens, look.settings, w, h, in, out, map.buf ? &map : nullptr);
    convert(b, K_STORE, out.buf, w, dst.buf, dst.stride, dst.half, w, h);
}
