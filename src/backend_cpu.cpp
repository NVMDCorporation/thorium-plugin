#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "backend.h"

namespace cpu {

struct float4 { float x, y, z, w; };
inline float4 F4(float x, float y, float z, float w) { return {x, y, z, w}; }
inline float4 operator+(float4 a, float4 b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
inline float4 operator*(float4 a, float s) { return {a.x * s, a.y * s, a.z * s, a.w * s}; }

#define GLOBAL
#define PARAMS const Params*
#define PASS const Pass*
#define FN static inline
#define SQRT std::sqrt
#define EXP std::exp
#define LOG2 std::log2
#define LOG10 std::log10
#define EXP2 std::exp2
#define EXP10(x) std::pow(10.0f, (x))
#define POW std::pow
#define SIN std::sin
#define COS std::cos
#define FABS std::fabs
#define FLOOR std::floor
#define FMIN std::fmin
#define FMAX std::fmax
#define ENTRY(n)
#include "kernels.cl"

using PixelFn = void (*)(const float4*, const float4*, const float4*, const float4*, float4*,
                         const Params*, const Pass*, int, int);
const PixelFn kFns[K_COUNT] = {px_prep, px_down, px_bokeh, px_aberr, px_up,
                               px_bright, px_streak, px_tint, px_ghost, px_final, px_shrink, px_load, px_store, px_merge, px_scale, px_crowd, px_coc, px_peak, px_place, px_seek};

class CpuBackend : public Backend {
public:
    const char* name() const override { return "CPU"; }
    Buf alloc(size_t bytes) override {
        void* p = std::malloc(bytes);
        if (!p) throw std::bad_alloc();
        return p;
    }
    void release(Buf b) override { std::free(b); }
    void upload(Buf dst, const void* src, size_t n) override { std::memcpy(dst, src, n); }
    void download(void* dst, Buf src, size_t n) override { std::memcpy(dst, src, n); }
    void begin(const Params& p) override { params_ = p; }
    void end() override {}

    void run(Kernel k, const Buf in[4], Buf out, const Pass& q) override {
        PixelFn fn = kFns[k];
        rows(q.h, size_t(q.w) * q.h, [&](int y) {
            for (int x = 0; x < q.w; x++)
                fn(static_cast<const float4*>(in[0]), static_cast<const float4*>(in[1]),
                   static_cast<const float4*>(in[2]), static_cast<const float4*>(in[3]),
                   static_cast<float4*>(out), &params_, &q, x, y);
        });
    }
    void copyImage(Buf dst, int ds, Buf src, int ss, int w, int h) override {
        for (int y = 0; y < h; y++)
            std::memmove(static_cast<float4*>(dst) + ptrdiff_t(y) * ds,
                         static_cast<const float4*>(src) + ptrdiff_t(y) * ss, sizeof(float4) * w);
    }

private:
    template <class F> void rows(int h, size_t pixels, F f) {
        int n = pixels < 4096 ? 1 : int(std::max(1u, std::thread::hardware_concurrency()));
        n = std::min(n, h);
        std::atomic<int> next{0};
        auto work = [&] {
            for (int y; (y = next.fetch_add(4)) < h && !stopped();)
                for (int i = y; i < std::min(y + 4, h); i++) f(i);
        };
        std::vector<std::thread> pool;
        for (int i = 1; i < n; i++) pool.emplace_back(work);
        work();
        for (auto& t : pool) t.join();
    }
    Params params_{};
};

}  // namespace cpu

std::shared_ptr<Backend> makeCpuBackend() { return std::make_shared<cpu::CpuBackend>(); }
