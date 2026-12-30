// bench [RESOURCES_FOLDER]: how long each part of a frame takes on this computer.
#include <chrono>
#include <cstdio>
#include <functional>
#include <thread>

#include "depth.h"
#include "engine.h"
#include "gpuhost.h"
#include "scene.h"

extern const char* const kLensData;

static double ms(const std::function<void()>& f, int n) {
    f();                                        // the first one also sets things up
    const auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < n; i++) f();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count() / n;
}

// Times every step on its own, by waiting for each to finish.
class Stopwatch : public Backend {
public:
    explicit Stopwatch(std::shared_ptr<Backend> b) : b_(b) {}
    const char* name() const override { return b_->name(); }
    Buf alloc(size_t n) override { return b_->alloc(n); }
    void release(Buf b) override { b_->release(b); }
    void upload(Buf d, const void* s, size_t n) override { b_->upload(d, s, n); }
    void download(void* d, Buf s, size_t n) override { b_->download(d, s, n); }
    void begin(const Params& p) override { p_ = p; }
    void end() override {}
    void run(Kernel k, const Buf in[4], Buf out, const Pass& q) override {
        float probe[4];
        const auto t = std::chrono::steady_clock::now();
        b_->begin(p_);
        b_->run(k, in, out, q);
        b_->end();
        b_->download(probe, out, sizeof probe);
        spent[k] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    }
    void copyImage(Buf d, int ds, Buf s, int ss, int w, int h) override {
        b_->begin(p_);
        b_->copyImage(d, ds, s, ss, w, h);
        b_->end();
    }
    double spent[K_COUNT] = {};

private:
    std::shared_ptr<Backend> b_;
    Params p_;
};

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    LensDb db;
    db.parse(kLensData);
    const Lens& lens = db.lenses()[size_t(db.indexOf("helios44"))];
    GpuHost gpu;
    if (!gpu.queue) std::printf("no graphics device, timing the processor\n");
    const auto backend = gpu.queue ? gpu.backend() : makeCpuBackend();
    Workspace ws(backend);
    std::vector<float> small, map;
    makeScene(small, map, 518, 294, 518);
    Buf depthBuf = backend->alloc(map.size() * 4);
    backend->upload(depthBuf, map.data(), map.size() * 4);
    DepthMap d{depthBuf, 518, 294, 518};
    for (int w : {1920, 3840}) {
        if (!gpu.queue && w > 1920) break;
        const int h = w * 9 / 16;
        std::vector<float> in, unused;
        makeScene(in, unused, w, h, w);
        Buf a = backend->alloc(in.size() * 4), b = backend->alloc(in.size() * 4);
        backend->upload(a, in.data(), in.size() * 4);
        float probe[4];
        auto time = [&](const char* what, bool draft, const std::function<void(Settings&)>& set) {
            Settings s;
            s.draft = draft;
            set(s);
            std::printf("%d %-22s %s %7.1f ms\n", w, what, draft ? "draft" : "full ",
                        ms([&] { renderLens(ws, lens, s, w, h, {a, w}, {b, w}, &d); backend->download(probe, b, sizeof probe); }, gpu.queue ? 10 : 1));
        };
        auto steps = [&](const char* what, bool draft, float blur, bool best) {
            Settings s;
            s.draft = draft; s.blur = blur; s.best = best;
            auto watch = std::make_shared<Stopwatch>(backend);
            Workspace own(watch);
            const int n = gpu.queue ? 5 : 1;
            renderLens(own, lens, s, w, h, {a, w}, {b, w}, &d);
            for (double& t : watch->spent) t = 0;
            for (int i = 0; i < n; i++) renderLens(own, lens, s, w, h, {a, w}, {b, w}, &d);
            std::printf("%d steps, %s:", w, what);
            for (int k = 0; k < K_COUNT; k++) if (watch->spent[k] / n >= 0.3) std::printf(" %s %.1f", kKernelNames[k] + 2, watch->spent[k] / n);
            std::printf("\n");
        };
        steps("draft", true, Settings{}.blur, false);
        steps("full", false, Settings{}.blur, false);
        steps("full, no blur", false, 0, false);
        if (gpu.queue) steps("best", false, Settings{}.blur, true);
        for (bool draft : {false, true}) {
            time("lens and blur", draft, [](Settings&) {});
            time("no blur", draft, [](Settings& s) { s.blur = 0; });
            if (!draft) time("lens and blur, best", draft, [](Settings& s) { s.best = true; });
            std::vector<float> t;
            int dw, dh;
            depth::inputSize(w, h, draft, dw, dh);
            std::printf("%d shrink for depth       %7.1f ms\n", w, ms([&] { shrinkForDepth(ws, Settings{}, w, h, {a, w}, dw, dh, 1, t); }, 5));
        }
        backend->release(a);
        backend->release(b);
    }
    if (argc > 1) {
        depth::setFolder(argv[1]);
        std::printf("depth map: %s\n", depth::problem().empty() ? "ready" : depth::problem().c_str());
        {
            int w, h, k = 0;
            depth::inputSize(1920, 1080, false, w, h);
            std::printf("depth %dx%d %7.1f ms\n", w, h, ms([&] {
                std::vector<float> x(size_t(w) * h * 4);
                k++;
                for (size_t i = 0; i < x.size(); i++) x[i] = float((i * 7 + size_t(k) * 13) % 97) / 97;
                depth::estimate(x, w, h);
            }, 3));
        }
        // a moving shot played as a draft: what the depth map adds to each frame
        int w, h;
        depth::inputSize(1920, 1080, true, w, h);
        std::vector<float> wide, unused;
        makeScene(wide, unused, w + 100, h, w + 100);
        double most = 0, sum = 0;
        const int frames = 48;
        for (int k = 0; k < frames; k++) {
            std::vector<float> x(size_t(w) * h * 4);
            for (int y = 0; y < h; y++) for (int i = 0; i < w * 4; i++) x[size_t(y) * w * 4 + i] = std::min(wide[(size_t(y) * (w + 100) + k * 2) * 4 + i], 1.0f);
            const auto t = std::chrono::steady_clock::now();
            depth::estimate(x, w, h, true);
            const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
            if (k) { most = std::max(most, took); sum += took; }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        std::printf("depth while playing a draft %7.1f ms, at most %.1f\n", sum / (frames - 1), most);
        depth::finish();
    }
    return 0;
}
