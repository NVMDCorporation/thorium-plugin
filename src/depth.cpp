#include "depth.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <list>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "dynlib.h"

#ifdef HAVE_ORT
#include <onnxruntime_c_api.h>
#endif

namespace depth {
namespace {

std::mutex gLock;                     // everything below
std::mutex gRun;                      // the estimator, which works on one picture at a time; taken before gLock
std::string gFolder;

#ifdef HAVE_ORT
class Estimator {
public:
    explicit Estimator(const std::string& folder) {
        const std::string sep = "/";
        if (!std::ifstream(folder + sep + "depth.onnx")) throw std::runtime_error("the depth map file is not installed");
#ifdef _WIN32
        // By its full path, spelled the way Windows asks for, and with its own folder
        // searched first: Windows comes with an older copy of the same name.
        std::string file = folder + "\\onnxruntime.dll";
        std::replace(file.begin(), file.end(), '/', '\\');
        void* lib = reinterpret_cast<void*>(LoadLibraryExA(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH));
#elif defined(__APPLE__)
        void* lib = openLibrary((folder + sep + "libonnxruntime.dylib").c_str());
#else
        // Ours keeps its C++ library to itself (tools/get_linux_runtime.sh), so it cannot
        // mix with the host's. No DEEPBIND: Resolve brings its own malloc and free, and
        // the runtime must use the same ones as the rest of the program.
        void* lib = openLibrary((folder + sep + "libonnxruntime.so").c_str());
#endif
        if (!lib) throw std::runtime_error("the depth runtime is missing from the plugin folder");
        auto base = reinterpret_cast<const OrtApiBase* (*)()>(findSymbol(lib, "OrtGetApiBase"));
        api_ = base ? base()->GetApi(ORT_API_VERSION) : nullptr;
        if (!api_) throw std::runtime_error("the depth runtime has the wrong version");
        check(api_->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "depth", &env_));
        check(api_->DisableTelemetryEvents(env_));      // on Windows it writes notes for the system's own diagnostics
        std::string path = folder + sep + "depth.onnx";
        // On the processor everywhere. Apple's CoreML does this work in many small
        // pieces and needs more than twice as long.
        if (!open(path)) throw std::runtime_error("the depth map file could not be opened: " + error_);
    }
    // Never destroyed: tearing the runtime down while the host exits can hang.

    std::vector<float> run(const std::vector<float>& rgba, int w, int h, int& ow, int& oh) {
        static const float mean[3] = {0.485f, 0.456f, 0.406f}, dev[3] = {0.229f, 0.224f, 0.225f};
        const size_t n = size_t(w) * h;
        std::vector<float> x(n * 3);
        // our pictures start with the bottom row, and the estimator knows the world the right way up
        for (int y = 0; y < h; y++)
            for (size_t i = 0; i < size_t(w); i++)
                for (int c = 0; c < 3; c++)
                    x[c * n + size_t(h - 1 - y) * size_t(w) + i] = (rgba[(size_t(y) * size_t(w) + i) * 4 + size_t(c)] - mean[c]) / dev[c];
        const int64_t shape[4] = {1, 3, h, w};
        OrtMemoryInfo* mem = nullptr;
        check(api_->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mem));
        OrtValue* in = nullptr;
        OrtStatus* st = api_->CreateTensorWithDataAsOrtValue(mem, x.data(), x.size() * 4, shape, 4,
                                                            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in);
        api_->ReleaseMemoryInfo(mem);
        check(st);
        OrtValue* out = nullptr;
        const char* ins[1] = {input_.c_str()};
        const char* outs[1] = {output_.c_str()};
        const OrtValue* inv[1] = {in};
        st = api_->Run(session_, nullptr, ins, inv, 1, outs, 1, &out);
        api_->ReleaseValue(in);
        check(st);
        std::vector<float> z;
        OrtTensorTypeAndShapeInfo* info = nullptr;
        float* data = nullptr;
        size_t dims = 0;
        int64_t d[8] = {};
        st = api_->GetTensorTypeAndShape(out, &info);
        if (!st) st = api_->GetDimensionsCount(info, &dims);
        if (!st && dims >= 2 && dims <= 8) st = api_->GetDimensions(info, d, dims);
        if (!st) st = api_->GetTensorMutableData(out, reinterpret_cast<void**>(&data));
        if (info) api_->ReleaseTensorTypeAndShapeInfo(info);
        if (!st && data && dims >= 2 && dims <= 8) {
            oh = int(d[dims - 2]); ow = int(d[dims - 1]);
            for (int y = oh - 1; ow > 0 && y >= 0; y--) z.insert(z.end(), data + size_t(y) * ow, data + size_t(y + 1) * ow);
        }
        api_->ReleaseValue(out);
        check(st);
        if (z.empty()) throw std::runtime_error("the depth map file gave an unexpected result");
        return z;
    }

private:
    void check(OrtStatus* s) {
        if (!s) return;
        std::string m = api_->GetErrorMessage(s);
        api_->ReleaseStatus(s);
        throw std::runtime_error("depth: " + m);
    }
    bool open(const std::string& path) {
        OrtSessionOptions* o = nullptr;
        check(api_->CreateSessionOptions(&o));
        OrtStatus* s = api_->SetSessionGraphOptimizationLevel(o, ORT_ENABLE_ALL);
        int threads = std::max(1, std::min(8, int(std::thread::hardware_concurrency()) - 1));
        if (!s) s = api_->SetIntraOpNumThreads(o, threads);
        // idle workers must sleep, not spin: the host needs the processor
        if (!s) s = api_->AddSessionConfigEntry(o, "session.intra_op.allow_spinning", "0");
#ifdef _WIN32
        std::wstring wide(size_t(MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wide[0], int(wide.size()));
        const wchar_t* p = wide.c_str();
#else
        const char* p = path.c_str();
#endif
        if (!s) s = api_->CreateSession(env_, p, o, &session_);
        api_->ReleaseSessionOptions(o);
        if (s) {
            error_ = api_->GetErrorMessage(s);
            api_->ReleaseStatus(s);
            return false;
        }
        OrtAllocator* al = nullptr;
        check(api_->GetAllocatorWithDefaultOptions(&al));
        char* n = nullptr;
        check(api_->SessionGetInputName(session_, 0, al, &n));
        input_ = n;
        check(api_->AllocatorFree(al, n));
        check(api_->SessionGetOutputName(session_, 0, al, &n));
        output_ = n;
        check(api_->AllocatorFree(al, n));
        return true;
    }
    const OrtApi* api_ = nullptr;
    OrtEnv* env_ = nullptr;
    OrtSession* session_ = nullptr;
    std::string input_, output_, error_;
};
#endif

struct Entry { uint64_t key; MapPtr map; };
std::list<Entry> gCache;              // most recent first
constexpr size_t kCacheMax = 96, kCacheFloats = 32u << 20;      // maps, and 128 MB in all

uint64_t fingerprint(const std::vector<float>& v, int w, int h) {
    uint64_t k = 1469598103934665603ull ^ (uint64_t(w) << 32 | uint32_t(h));
    for (float f : v) {
        // to 1/1024: rounding differences between devices must not cause a new run
        k = (k ^ uint64_t(uint32_t(int(f * 1024.0f + 0.5f)))) * 1099511628211ull;
        k ^= k >> 29;
    }
    return k;
}

int clampi(int v, int n) { return std::min(std::max(v, 0), n - 1); }
constexpr int kBlock = 14;            // how finely movement is measured, in pixels of the small picture

float unit(float v) { return std::min(std::max(v, 0.0f), 1.0f); }

// Splits rows 0..n between a few threads.
template <class F>
void inBands(int n, F work) {
    const int k = std::max(1, std::min(8, int(std::thread::hardware_concurrency())));
    std::vector<std::thread> t;
    for (int i = 1; i < k; i++) t.emplace_back([=] { work(n * i / k, n * (i + 1) / k); });
    work(0, n / k);
    for (std::thread& x : t) x.join();
}

// Half the size, by the mean of four pixels.
std::vector<float> halve(const std::vector<float>& a, int w, int h) {
    const int hw = w / 2, hh = h / 2;
    std::vector<float> o(size_t(hw) * hh * 4);
    for (int y = 0; y < hh; y++) {
        const float* p = &a[size_t(2 * y) * w * 4];
        const float* q = p + size_t(w) * 4;
        float* t = &o[size_t(y) * hw * 4];
        for (int x = 0; x < hw; x++, p += 8, q += 8, t += 4)
            for (int c = 0; c < 4; c++) t[c] = 0.25f * (p[c] + p[c + 4] + q[c] + q[c + 4]);
    }
    return o;
}

MapPtr withDepths(const Map& m, std::vector<float> z) {
    auto o = std::make_shared<Map>();
    o->w = m.w; o->h = m.h; o->lo = m.lo; o->hi = m.hi;
    o->z = std::move(z);
    return o;
}

#ifdef HAVE_ORT
Estimator* gEstimator = nullptr;
#endif
std::once_flag gOnce;
std::atomic<bool> gLoaded{false};
std::string gProblem;
std::thread* gLoader = nullptr;

// The last picture the estimator saw for a draft, and how often its map was used again.
struct Last { std::shared_ptr<const std::vector<float>> rgba, small; int w = 0, h = 0, reused = 0; MapPtr map; double frame = 0; };
Last gLast;
Motion gMotion;                                         // how things moved in a frame, last time a draft looked
MapPtr gShown;                                          // the map that draft got
double gShownFrame = 0;
std::chrono::steady_clock::time_point gLastDraft;       // when the last draft got its map
std::thread* gWorker = nullptr;
bool gBusy = false;                                     // the worker has a picture
std::condition_variable gDone;
const void* gClip = nullptr;                            // whose picture that was, and when
double gFrame = 0;
int gAgain = 0;
constexpr int kStillReuse = 3, kMostBehind = 8, kMostAgain = 1;
constexpr std::chrono::milliseconds kPause(250);

void openModel() {
#ifdef HAVE_ORT
    try {
        gEstimator = new Estimator(gFolder);
    } catch (const std::exception& e) {
        gProblem = e.what();
    }
#else
    gProblem = "this build has no built-in depth map";
#endif
    gLoaded = true;
}
void load() { std::call_once(gOnce, openModel); }

}  // namespace

void setFolder(const std::string& path) {
    std::lock_guard<std::mutex> g(gLock);
    if (gFolder.empty()) gFolder = path;
}

std::string problem() {
    load();
    return gProblem;
}

void prepare() {
    std::lock_guard<std::mutex> g(gLock);
    if (!gLoader && !gLoaded) gLoader = new std::thread(load);
}

std::string knownProblem() { return gLoaded ? gProblem : ""; }

void finish() {
    std::thread *a = nullptr, *b = nullptr;
    {
        std::lock_guard<std::mutex> g(gLock);
        std::swap(a, gLoader);
        std::swap(b, gWorker);
    }
    for (std::thread* t : {a, b}) if (t) { t->join(); delete t; }
}

void inputSize(int fw, int fh, bool draft, int& w, int& h) {
    // Twice what the estimator gets: the outlines come from the picture.
    const int longSide = draft ? 294 : 770;
    constexpr int times = 2;
    double k = double(longSide) / std::max(fw, fh);
    auto snap = [](double v) { return std::max(1, int(v / 14.0 + 0.5)) * 14 * times; };
    w = snap(fw * k);
    h = snap(fh * k);
}

bool alike(const std::vector<float>& a, const std::vector<float>& b) {
    const int tiles = 8;                         // a small thing that moves must count too
    const size_t n = a.size() / tiles;
    for (int t = 0; t < tiles; t++) {
        float d = 0;
        for (size_t i = t * n; i < (t + 1) * n; i++) d += std::fabs(a[i] - b[i]);
        if (d > 0.012f * n) return false;
    }
    return true;
}

bool sameShot(const std::vector<float>& a, const std::vector<float>& b, int w, int h) {
    // in coarse tiles, so that small things may move
    const int across = 12, down = 8;
    struct Tiles { double sum[across * down][3] = {}; } ta, tb;
    std::vector<double> count(across * down, 0);
    double mean[3] = {}, change = 0, contrast = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const int t = y * down / h * across + x * across / w;
            const size_t i = (size_t(y) * w + x) * 4;
            count[t]++;
            for (int c = 0; c < 3; c++) {
                ta.sum[t][c] += a[i + c]; tb.sum[t][c] += b[i + c];
                mean[c] += a[i + c] / (double(w) * h);
            }
        }
    for (int t = 0; t < across * down; t++)
        for (int c = 0; c < 3 && count[t] > 0; c++) {
            change += std::fabs(ta.sum[t][c] - tb.sum[t][c]);
            contrast += std::fabs(ta.sum[t][c] - mean[c] * count[t]);
        }
    return change < 0.4 * contrast + 0.01 * w * h;
}

// The estimator's map is soft at the outlines of things: a few of its pixels lie half-way
// between near and far, where nothing is. Each pixel of the picture there asks which
// side the pixels around it that look alike are on, and joins them.
std::vector<float> fitToPicture(const std::vector<float>& rgba, int w, int h, const std::vector<float>& z, int zw, int zh, float range) {
    constexpr int kAround = 2, kLook = 5;                    // map pixels, picture pixels
    const size_t zn = size_t(zw) * zh, n = size_t(w) * h;
    std::vector<float> a(zn), b(zn), lo(zn), hi(zn);         // the farthest and the nearest close by
    for (int y = 0; y < zh; y++)
        for (int x = 0; x < zw; x++) {
            const auto from = z.begin() + ptrdiff_t(y) * zw;
            const auto m = std::minmax_element(from + std::max(0, x - kAround), from + std::min(zw, x + kAround + 1));
            a[size_t(y) * zw + x] = *m.first; b[size_t(y) * zw + x] = *m.second;
        }
    for (int y = 0; y < zh; y++)
        for (int x = 0; x < zw; x++) {
            float l = a[size_t(y) * zw + x], m = b[size_t(y) * zw + x];
            for (int j = std::max(0, y - kAround); j <= std::min(zh - 1, y + kAround); j++) {
                l = std::min(l, a[size_t(j) * zw + x]); m = std::max(m, b[size_t(j) * zw + x]);
            }
            lo[size_t(y) * zw + x] = l; hi[size_t(y) * zw + x] = m;
        }
    std::vector<float> full(n), deep(n), edge(n);
    inBands(h, [&, w, h, zw, zh](int y0, int y1) {
        for (int y = y0; y < y1; y++) {
            float fy = std::max((float(y) + 0.5f) * float(zh) / float(h) - 0.5f, 0.0f);
            const int iy = std::min(int(fy), zh - 1), jy = std::min(iy + 1, zh - 1);
            fy -= float(iy);
            for (int x = 0; x < w; x++) {
                float fx = std::max((float(x) + 0.5f) * float(zw) / float(w) - 0.5f, 0.0f);
                const int ix = std::min(int(fx), zw - 1), jx = std::min(ix + 1, zw - 1);
                fx -= float(ix);
                auto at = [&](const std::vector<float>& s) {
                    return (s[size_t(iy) * zw + ix] * (1 - fx) + s[size_t(iy) * zw + jx] * fx) * (1 - fy) +
                           (s[size_t(jy) * zw + ix] * (1 - fx) + s[size_t(jy) * zw + jx] * fx) * fy;
                };
                const size_t i = size_t(y) * w + x;
                full[i] = at(z); deep[i] = at(lo); edge[i] = at(hi) - deep[i];
            }
        }
    });
    std::vector<float> out = full;
    inBands(h, [&, w, h, range](int y0, int y1) {
        for (int y = y0; y < y1; y++)
            for (int x = 0; x < w; x++) {
                const size_t i = size_t(y) * w + x;
                const float back = deep[i], step = edge[i], much = unit((step / range - 0.05f) / 0.07f);
                if (much <= 0) continue;                     // a slope, or nothing at all
                const float* c = &rgba[i * 4];
                float front = unit((full[i] - back) / step) * 0.02f, all = 0.02f;
                for (int v = std::max(0, y - kLook); v <= std::min(h - 1, y + kLook); v++)
                    for (int u = std::max(0, x - kLook); u <= std::min(w - 1, x + kLook); u++) {
                        const size_t q = size_t(v) * w + u;
                        const float* e = &rgba[q * 4];
                        const float d0 = e[0] - c[0], d1 = e[1] - c[1], d2 = e[2] - c[2];
                        const float d = (d0 * d0 + d1 * d1 + d2 * d2) * 300.0f;
                        if (d > 12) continue;
                        const float m = unit((full[q] - back) / step), sure = 2 * m - 1;
                        const float r = float((u - x) * (u - x) + (v - y) * (v - y)) / float(2 * kLook * kLook);
                        const float k = (1 - 0.8f * r) * (sure * sure + 0.02f) / (1 + d * d);
                        front += k * m; all += k;
                    }
                float m = unit((front / all - 0.3f) / 0.4f);
                m = m * m * (3 - 2 * m);
                out[i] = full[i] + (back + step * m - full[i]) * much;
            }
    });
    return out;
}

// How far apart two pictures are around two places in them. Gives up past `most`.
static float mismatch(const std::vector<float>& a, int ax, int ay, const std::vector<float>& b, int bx, int by, int w, int h, int reach, int step, float most = 1e9f) {
    const int n = 2 * (reach / step) + 1;
    float d = 0;
    most *= float(n * n);
    for (int v = -reach; v <= reach && d <= most; v += step)
        for (int u = -reach; u <= reach; u += step) {
            const float* p = &a[(size_t(clampi(ay + v, h)) * w + clampi(ax + u, w)) * 4];
            const float* q = &b[(size_t(clampi(by + v, h)) * w + clampi(bx + u, w)) * 4];
            d += std::fabs(p[0] - q[0]) + std::fabs(p[1] - q[1]) + std::fabs(p[2] - q[2]);
        }
    return d / float(n * n);
}

Motion motionBetween(const std::vector<float>& from, const std::vector<float>& to, int w, int h) {
    Motion m;
    m.across = std::max(1, w / kBlock); m.down = std::max(1, h / kBlock); m.block = kBlock;
    m.x.assign(size_t(m.across) * m.down, 0); m.y = m.x;
    const std::vector<float> a = halve(from, w, h), b = halve(to, w, h);
    const int hw = w / 2, hh = h / 2, look = 12;
    // a longer way must be clearly better, or flat areas would wander
    auto way = [](int x, int y) { return 0.0004f * std::sqrt(float(x * x + y * y)); };
    inBands(m.down, [&](int y0, int y1) {
        for (int j = y0; j < y1; j++)
            for (int i = 0; i < m.across; i++) {
                const int cx = i * kBlock + kBlock / 2, cy = j * kBlock + kBlock / 2;
                int bx = 0, by = 0;
                float best = mismatch(b, cx / 2, cy / 2, a, cx / 2, cy / 2, hw, hh, 5, 2);
                for (int v = -look; v <= look; v++)
                    for (int u = -look; u <= look; u++) {
                        const float off = way(2 * u, 2 * v);
                        if (off >= best) continue;
                        const float d = off + mismatch(b, cx / 2, cy / 2, a, cx / 2 - u, cy / 2 - v, hw, hh, 5, 2, best - off);
                        if (d < best) { best = d; bx = u; by = v; }
                    }
                const int mx = 2 * bx, my = 2 * by;
                best = 1e9f;
                for (int v = my - 1; v <= my + 1; v++)
                    for (int u = mx - 1; u <= mx + 1; u++) {
                        const float d = mismatch(to, cx, cy, from, cx - u, cy - v, w, h, 8, 2) + way(u, v);
                        if (d < best) { best = d; bx = u; by = v; }
                    }
                // and between the pixels: the lowest point of a curve through the three beside it
                auto finer = [&](int u, int v) {
                    const float l = mismatch(to, cx, cy, from, cx - bx + u, cy - by + v, w, h, 8, 2), c = mismatch(to, cx, cy, from, cx - bx, cy - by, w, h, 8, 2),
                                r = mismatch(to, cx, cy, from, cx - bx - u, cy - by - v, w, h, 8, 2), bend = l + r - 2 * c;
                    return bend > 1e-6f ? std::min(std::max(0.5f * (l - r) / bend, -0.5f), 0.5f) : 0.0f;
                };
                m.x[size_t(j) * m.across + i] = float(bx) + finer(1, 0);
                m.y[size_t(j) * m.across + i] = float(by) + finer(0, 1);
            }
    });
    return m;
}

std::vector<float> follow(const std::vector<float>& z, const std::vector<float>& from, const std::vector<float>& to, int w, int h, const Motion& m, float range) {
    std::vector<float> out(z.size());
    std::vector<int> ways(m.x.size() * 2);
    for (size_t i = 0; i < m.x.size(); i++) { ways[2 * i] = int(std::lround(m.x[i])); ways[2 * i + 1] = int(std::lround(m.y[i])); }
    inBands(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; y++)
            for (int x = 0; x < w; x++) {
                // where the block here and those around it say this came from
                const int bi = x / m.block, bj = y / m.block;
                size_t place[9];
                int way[9], n = 0;
                float lo = 1e30f, hi = -1e30f;
                for (int k = 0; k < 9; k++) {
                    const int q = clampi(bj + ((k + 4) / 3) % 3 - 1, m.down) * m.across + clampi(bi + (k + 1) % 3 - 1, m.across);
                    const size_t p = size_t(clampi(y - ways[size_t(q) * 2 + 1], h)) * w + clampi(x - ways[size_t(q) * 2], w);
                    bool old = false;
                    for (int t = 0; t < n; t++) old |= place[t] == p;
                    if (old) continue;
                    place[n] = p; way[n++] = q;
                    lo = std::min(lo, z[p]); hi = std::max(hi, z[p]);
                }
                size_t source = place[0];
                if (hi - lo > 0.03f * range) {
                    // an outline: the way that explains the picture best has it
                    float best = 1e9f;
                    for (int t = 0; t < n; t++) {
                        const float d = mismatch(to, x, y, from, x - ways[size_t(way[t]) * 2], y - ways[size_t(way[t]) * 2 + 1], w, h, 2, 2, best);
                        if (d < best) { best = d; source = place[t]; }
                    }
                }
                out[size_t(y) * w + x] = z[source];
            }
    });
    return out;
}

std::vector<float> carryOn(const std::vector<float>& z, int w, int h, const Motion& m, float frames) {
    std::vector<float> out = z;
    auto block = [&](int x, int y) { return size_t(clampi(y / m.block, m.down)) * m.across + clampi(x / m.block, m.across); };
    // Nothing to do where all is at one depth.
    std::vector<float> least(m.x.size(), 1e30f), most(m.x.size(), -1e30f);
    float lo = 1e30f, hi = -1e30f;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const size_t q = block(x, y);
            const float v = z[size_t(y) * w + x];
            least[q] = std::min(least[q], v); most[q] = std::max(most[q], v);
        }
    for (size_t q = 0; q < least.size(); q++) { lo = std::min(lo, least[q]); hi = std::max(hi, most[q]); }
    // the different ways around each block
    struct Ways { int n = 0; float u[9], v[9]; };
    std::vector<Ways> ways(m.x.size());
    for (int j = 0; j < m.down; j++)
        for (int i = 0; i < m.across; i++) {
            Ways& o = ways[size_t(j) * m.across + i];
            float bottom = 1e30f, top = -1e30f;
            for (int k = 0; k < 9; k++) {
                const size_t q = size_t(clampi(j + k / 3 - 1, m.down)) * m.across + clampi(i + k % 3 - 1, m.across);
                bottom = std::min(bottom, least[q]); top = std::max(top, most[q]);
            }
            if (top - bottom < 0.06f * (hi - lo)) continue;
            for (int k = 0; k < 9; k++) {
                const size_t q = size_t(clampi(j + ((k + 4) / 3) % 3 - 1, m.down)) * m.across + clampi(i + (k + 1) % 3 - 1, m.across);
                const float u = m.x[q] * frames, v = m.y[q] * frames;
                bool old = false;
                for (int t = 0; t < o.n; t++) old |= std::fabs(o.u[t] - u) + std::fabs(o.v[t] - v) < 0.3f;
                if (!old) { o.u[o.n] = u; o.v[o.n++] = v; }
            }
        }
    inBands(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; y++)
            for (int x = 0; x < w; x++) {
                // what is nearest of all that arrives here
                const Ways& all = ways[block(x, y)];
                float top = -1e30f;
                for (int k = 0; k < all.n; k++) {
                    const float u = all.u[k], v = all.v[k], sx = float(x) - u, sy = float(y) - v;
                    if (sx < 0 || sy < 0 || sx > float(w - 1) || sy > float(h - 1)) continue;
                    const int ix = std::min(int(sx), w - 2), iy = std::min(int(sy), h - 2);
                    const size_t there = block(int(sx + 0.5f), int(sy + 0.5f));
                    if (std::fabs(m.x[there] * frames - u) + std::fabs(m.y[there] * frames - v) > 0.75f) continue;
                    const float fx = sx - float(ix), fy = sy - float(iy);
                    const float* p = &z[size_t(iy) * w + ix];
                    top = std::max(top, (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[w] * (1 - fx) + p[w + 1] * fx) * fy);
                }
                if (top > -1e30f) out[size_t(y) * w + x] = top;
            }
    });
    return out;
}

// Under gLock.
static MapPtr remembered(uint64_t key) {
    for (auto it = gCache.begin(); it != gCache.end(); ++it)
        if (it->key == key) {
            gCache.splice(gCache.begin(), gCache, it);
            return it->map;
        }
    return nullptr;
}

// Runs the estimator unless someone else has just done this picture.
static MapPtr compute(const std::vector<float>& rgba, int w, int h, uint64_t key) {
    std::lock_guard<std::mutex> run(gRun);
    {
        std::lock_guard<std::mutex> g(gLock);
        if (MapPtr m = remembered(key)) return m;
    }
#ifdef HAVE_ORT
    if (gEstimator) {
        auto m = std::make_shared<Map>();
        m->z = gEstimator->run(halve(rgba, w, h), w / 2, h / 2, m->w, m->h);
        for (float& v : m->z) if (!std::isfinite(v)) v = 0;
        std::vector<float> s = m->z;
        size_t a = s.size() / 50, b = s.size() - 1 - a;
        std::nth_element(s.begin(), s.begin() + long(a), s.end());
        m->lo = s[a];
        std::nth_element(s.begin(), s.begin() + long(b), s.end());
        m->hi = std::max(s[b], m->lo + 1e-4f);
        m->z = fitToPicture(rgba, w, h, m->z, m->w, m->h, m->hi - m->lo);
        m->w = w; m->h = h;
        std::lock_guard<std::mutex> g(gLock);
        gCache.push_front({key, m});
        size_t floats = 0;
        for (const Entry& e : gCache) floats += e.map->z.size();
        while (gCache.size() > kCacheMax || (gCache.size() > 1 && floats > kCacheFloats)) {
            floats -= gCache.back().map->z.size();
            gCache.pop_back();
        }
        return m;
    }
#endif
    throw std::runtime_error(gProblem);
}

// Under gLock, with the worker idle.
static void startWorker(std::shared_ptr<const std::vector<float>> picture, std::shared_ptr<const std::vector<float>> small, int w, int h, uint64_t key, double frame) {
    if (gWorker) { gWorker->join(); delete gWorker; gWorker = nullptr; }
    gBusy = true;
    gWorker = new std::thread([picture, small, w, h, key, frame] {
        MapPtr m;
        try {
            m = compute(*picture, w, h, key);
        } catch (const std::exception&) {               // the next draft tries again and reports it
        }
        {
            std::lock_guard<std::mutex> g(gLock);
            gLast = {picture, small, w, h, 0, m, frame};
            gBusy = false;
        }
        gDone.notify_all();
    });
}

MapPtr again(const void* clip, double frame, int w, int h) {
    std::lock_guard<std::mutex> g(gLock);
    const auto now = std::chrono::steady_clock::now();
    if (!gShown || gShown->w != w || gShown->h != h || clip != gClip || std::fabs(frame - gFrame) > 4 || gAgain >= kMostAgain || now - gLastDraft >= kPause)
        return nullptr;
    gAgain++;
    gFrame = frame;
    gLastDraft = now;
    const float on = float(frame - gShownFrame);
    bool still = true;
    for (size_t i = 0; i < gMotion.x.size(); i++) still = still && std::fabs(gMotion.x[i] * on) < 0.25f && std::fabs(gMotion.y[i] * on) < 0.25f;
    return still ? gShown : withDepths(*gShown, carryOn(gShown->z, w, h, gMotion, on));
}

MapPtr estimate(const std::vector<float>& rgba, int w, int h, bool quick, const void* clip, double frame) {
    load();
    if (!quick) return compute(rgba, w, h, fingerprint(rgba, w, h));
    // half of it is enough to tell pictures apart by, and to see how things move
    const auto picture = std::make_shared<const std::vector<float>>(rgba), small = std::make_shared<const std::vector<float>>(halve(rgba, w, h));
    const uint64_t key = fingerprint(*small, w / 2, h / 2);

    std::unique_lock<std::mutex> g(gLock);
    struct Stamp { ~Stamp() { gLastDraft = std::chrono::steady_clock::now(); } } stamp;
    if (clip != gClip || std::fabs(frame - gFrame) > 4) gMotion = {};
    gClip = clip; gFrame = gShownFrame = frame; gAgain = 0;
    const bool playing = std::chrono::steady_clock::now() - gLastDraft < kPause;
    if (MapPtr m = remembered(key)) {
        if (!gBusy) gLast = {picture, small, w, h, 0, m, frame};
        return gShown = m;
    }
    if (gLast.map && gLast.w == w && gLast.h == h) {
        bool use = gLast.reused < kStillReuse && alike(*small, *gLast.small);
        if (!use && playing && sameShot(*small, *gLast.small, w / 2, h / 2)) {
            // The estimator is slower than the rest of a draft. While frames follow each
            // other closely it works beside them, and each takes the newest map there is.
            if (!gBusy) startWorker(picture, small, w, h, key, frame);
            else if (gLast.reused >= kMostBehind) gDone.wait(g, [] { return !gBusy; });
            use = gLast.map != nullptr;
        }
        if (use) {
            // that map is of an earlier picture: move it along with what moved since
            gLast.reused++;
            const Last last = gLast;
            Motion m = motionBetween(*last.small, *small, w / 2, h / 2);
            m.block *= 2;
            for (float& v : m.x) v *= 2;
            for (float& v : m.y) v *= 2;
            gShown = withDepths(*last.map, follow(last.map->z, *last.rgba, rgba, w, h, m, last.map->hi - last.map->lo));
            const float frames = float(frame - last.frame);
            if (frames != 0) {
                for (float& v : m.x) v /= frames;
                for (float& v : m.y) v /= frames;
                gMotion = std::move(m);
            }
            return gShown;
        }
    }
    g.unlock();
    MapPtr m;
    try {
        m = compute(rgba, w, h, key);
    } catch (...) {
        g.lock();
        throw;
    }
    g.lock();
    gLast = {picture, small, w, h, 0, m, frame};
    gAgain = kMostAgain;                                // until it is known how things move
    gMotion = {};                                       // nothing to go by after a cut
    return gShown = m;
}

std::vector<float> stabilise(const MapPtr& now, const std::vector<MapPtr>& before, float amount) {
    float lo = now->lo, hi = now->hi, ws = 1;
    std::vector<const Map*> use;
    for (auto& b : before)
        if (b && b->w == now->w && b->h == now->h) {
            lo += amount * b->lo; hi += amount * b->hi; ws += amount;
            use.push_back(b.get());
        }
    lo /= ws; hi /= ws;
    const float k = 1.0f / std::max(hi - lo, 1e-4f);
    std::vector<float> out(now->z.size() * 4);
    inBands(now->h, [&](int y0, int y1) {
        for (size_t i = size_t(y0) * now->w; i < size_t(y1) * now->w; i++) {
            float z = now->z[i], sum = z, w = 1;
            for (auto b : use) {
                float d = (b->z[i] - z) * k * 12.0f;       // something moved here: ignore the past
                float q = amount * std::exp(-d * d);
                sum += b->z[i] * q; w += q;
            }
            out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = unit((sum / w - lo) * k);
            out[i * 4 + 3] = 1;
        }
    });
    return out;
}

}  // namespace depth
