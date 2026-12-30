// A host as crowded as Resolve on Linux. Its program file exports an old copy of the C++
// library and a malloc of its own, and the system's C++ library is loaded too. Anything in
// the plugin folder that mixes these up crashes here, as it does in Resolve.
// Renders with the built-in depth map on the processor, and with CUDA and OpenCL where
// there is a card for them.
// usage: crowded_host PLUGIN_FILE
#include <dlfcn.h>
#include <link.h>
#include <malloc.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "check.h"
#include "engine.h"
#include "gpuhost.h"
#include "minihost.h"
#include "scene.h"

// ---- A malloc whose memory glibc's own free cannot take, and that cannot take glibc's.
extern "C" {
void* __libc_malloc(size_t);
void __libc_free(void*);
}
namespace {
struct Head { void* raw; size_t size; uint64_t mark; uint64_t end; };
constexpr uint64_t kMark = 0x54686f7269756d21ull;
void* take(size_t align, size_t n) {
    align = std::max(align, size_t(64));
    if (n > SIZE_MAX - align - sizeof(Head)) { errno = ENOMEM; return nullptr; }
    char* raw = static_cast<char*>(__libc_malloc(n + align + sizeof(Head)));
    if (!raw) return nullptr;
    char* p = reinterpret_cast<char*>((reinterpret_cast<uintptr_t>(raw) + sizeof(Head) + align - 1) / align * align);
    // glibc reads the last word as the size of the block, and no block is that big
    Head h = {raw, n, kMark, ~uint64_t(0) << 4};
    std::memcpy(p - sizeof h, &h, sizeof h);
    return p;
}
Head head(void* p) {
    Head h;
    std::memcpy(&h, static_cast<char*>(p) - sizeof h, sizeof h);
    if (h.mark != kMark) {
        static const char say[] = "FAIL  memory from another malloc was given to the host's free\n";
        if (write(1, say, sizeof say - 1)) {}
        std::abort();
    }
    return h;
}
}  // namespace
extern "C" {
__attribute__((visibility("default"))) void* malloc(size_t n) { return take(0, n); }
__attribute__((visibility("default"))) void free(void* p) {
    if (!p) return;
    const Head h = head(p);
    std::memset(static_cast<char*>(p) - sizeof h, 0, sizeof h);
    __libc_free(h.raw);
}
__attribute__((visibility("default"))) void* calloc(size_t a, size_t b) {
    size_t n;
    if (__builtin_mul_overflow(a, b, &n)) { errno = ENOMEM; return nullptr; }
    void* p = take(0, n);
    if (p) for (volatile char* c = static_cast<char*>(p); n; n--) *c++ = 0;      // not memset: the compiler would call calloc
    return p;
}
__attribute__((visibility("default"))) void* realloc(void* p, size_t n) {
    void* q = take(0, n);
    if (p && q) { std::memcpy(q, p, std::min(n, head(p).size)); free(p); }
    return q;
}
__attribute__((visibility("default"))) void* memalign(size_t a, size_t n) { return take(a, n); }
__attribute__((visibility("default"))) void* aligned_alloc(size_t a, size_t n) { return take(a, n); }
__attribute__((visibility("default"))) void* valloc(size_t n) { return take(4096, n); }
__attribute__((visibility("default"))) int posix_memalign(void** out, size_t a, size_t n) { *out = take(a, n); return *out ? 0 : ENOMEM; }
__attribute__((visibility("default"))) size_t malloc_usable_size(void* p) { return p ? head(p).size : 0; }
}

// Which function a loaded library ends up calling under a name, from its own tables.
void* calls(const char* file, const char* name) {
    void* lib = dlopen(file, RTLD_NOW | RTLD_NOLOAD);
    link_map* m = nullptr;
    if (!lib || dlinfo(lib, RTLD_DI_LINKMAP, &m)) return nullptr;
    const ElfW(Sym)* symbols = nullptr;
    const char* strings = nullptr;
    const ElfW(Rela)* tables[2] = {};
    size_t sizes[2] = {};
    for (const ElfW(Dyn)* d = m->l_ld; d->d_tag != DT_NULL; d++) {
        const auto at = d->d_un.d_ptr;
        if (d->d_tag == DT_SYMTAB) symbols = reinterpret_cast<const ElfW(Sym)*>(at);
        if (d->d_tag == DT_STRTAB) strings = reinterpret_cast<const char*>(at);
        if (d->d_tag == DT_JMPREL) tables[0] = reinterpret_cast<const ElfW(Rela)*>(at);
        if (d->d_tag == DT_PLTRELSZ) sizes[0] = d->d_un.d_val;
        if (d->d_tag == DT_RELA) tables[1] = reinterpret_cast<const ElfW(Rela)*>(at);
        if (d->d_tag == DT_RELASZ) sizes[1] = d->d_un.d_val;
    }
    for (int t = 0; t < 2; t++)
        for (size_t i = 0; i < sizes[t] / sizeof(ElfW(Rela)); i++)
            if (!std::strcmp(strings + symbols[ELF64_R_SYM(tables[t][i].r_info)].st_name, name))
                return *reinterpret_cast<void**>(m->l_addr + tables[t][i].r_offset);
    return nullptr;
}

// ---- A CUDA stream made the way a host would. stream is null when there is no card.
struct CudaHost {
    using Ptr = unsigned long long;
    void* stream = nullptr;
    int (*alloc)(Ptr*, size_t) = nullptr;
    int (*up)(Ptr, const void*, size_t) = nullptr;
    int (*down)(void*, Ptr, size_t) = nullptr;
    int (*sync)(void*) = nullptr;
    CudaHost() {
        void* l = openLibrary("libcuda.so.1");
        if (!l) return;
        bool ok = true;
        auto get = [&](auto& f, const char* n) { f = reinterpret_cast<std::decay_t<decltype(f)>>(findSymbol(l, n)); ok = ok && f; };
        int (*init)(unsigned) = nullptr;
        int (*device)(int*, int) = nullptr;
        int (*retain)(void**, int) = nullptr;
        int (*current)(void*) = nullptr;
        int (*make)(void**, unsigned) = nullptr;
        get(init, "cuInit"); get(device, "cuDeviceGet"); get(retain, "cuDevicePrimaryCtxRetain"); get(current, "cuCtxSetCurrent");
        get(make, "cuStreamCreate"); get(alloc, "cuMemAlloc_v2"); get(up, "cuMemcpyHtoD_v2"); get(down, "cuMemcpyDtoH_v2"); get(sync, "cuStreamSynchronize");
        int d = 0;
        void* c = nullptr;
        if (!ok || init(0) || device(&d, 0) || retain(&c, d) || current(c) || make(&stream, 0)) stream = nullptr;
    }
    void* buffer(const void* data, size_t n) {
        Ptr p = 0;
        check(!alloc(&p, n) && (!data || !up(p, data, n)), "memory on the CUDA card");
        return reinterpret_cast<void*>(p);
    }
};

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    check(dlsym(RTLD_DEFAULT, "_ZNSt6locale7classicEv") != nullptr, "this program exports the C++ library");
    check(dlsym(RTLD_DEFAULT, "free") == reinterpret_cast<void*>(&free), "this program exports its malloc");
    std::printf("the system's C++ library is %s\n", dlopen("libstdc++.so.6", RTLD_NOW | RTLD_LOCAL) ? "loaded too" : "not installed");

    MiniHost h(argv[1]);
    if (!h.plugin || !h.describe()) { check(false, "the plugin loads"); return report(); }
    const int W = 320, H = 180;
    std::vector<float> img, dep;
    makeScene(img, dep, W, H, W);
    const size_t bytes = img.size() * 4;
    Picture src, dst;
    std::vector<float> plain(img.size());
    auto fetch = [&](Picture& in, Picture& out) {
        h.fetch = [&](const std::string& n, double t) -> Picture* { return t < 0 || n == "Depth" ? nullptr : n == "Output" ? &out : &in; };
    };
    auto e = h.create(W, H);
    check(e != nullptr, "makes an instance");
    if (!e) return report();
    h.changed(*e, "depthSource");
    check(e->params["depthNote"]->sval == "Built-in", "the depth map is ready: " + e->params["depthNote"]->sval);
    e->params["view"]->i = 0;

    // both qualities, the depth map itself, so that a missing one shows, and the flares
    // of an anamorphic lens: found and placed by hand, then one that has to look for its
    // lamp first, which reads back from the card in the middle of a frame, and that one off
    auto passes = [&](const std::string& on, void* queue, const std::function<void(std::vector<float>&)>& read) {
        std::vector<std::vector<float>> got;
        for (int k = 0; k < 9; k++) {
            e->params["pictureQuality"]->i = k & 1;
            e->params["showDepth"]->i = k / 2 == 1;
            const bool flares = k >= 4, seek = k >= 6;
            e->params["flareMode"]->i = seek ? FLARES_MANUAL : flares ? FLARES_BOTH : FLARES_AUTO;
            e->params["light1Kind"]->i = seek ? LIGHT_PICTURE : LIGHT_ALWAYS;
            e->params["light1"]->d[0] = seek ? 0.77 : 0.5; e->params["light1"]->d[1] = seek ? 0.29 : 0.5;      // the scene's lamp is near
            e->params["light1Size"]->d[0] = seek ? 1 : 20;
            e->params["light1Reach"]->d[0] = 40;
            for (const char* n : {"mSwirl", "mBokeh", "mGlow", "mGhost"}) e->params[n]->d[0] = k == 7 ? 300 : 100;      // as far as they go
            e->params["light1Gain"]->d[0] = k == 8 ? 0 : 100;
            e->params["lensType"]->i = flares ? 2 : 0;
            h.changed(*e, "lensType");
            check(h.render(*e, 5, W, H, queue) == kOfxStatOK, "renders on " + on + ": " + h.lastMessage);
            got.emplace_back(img.size());
            read(got.back());
            double change = 0;
            bool fine = true;
            for (size_t i = 0; i < img.size(); i++) { fine = fine && std::isfinite(got[k][i]); change += std::fabs(got[k][i] - img[i]); }
            check(fine && change / img.size() > 0.001, "a good picture from " + on);
        }
        double flare = 0;
        for (size_t i = 0; i < img.size(); i++) flare += std::fabs(got[6][i] - got[8][i]);
        check(flare / img.size() > 1e-4, "finds the lamp and flares on " + on + ": " + std::to_string(flare / img.size()));
        std::printf("rendered on %s\n", on.c_str());
        return got;
    };
    setPicture(src, img.data(), W, H, W * 16);
    setPicture(dst, plain.data(), W, H, W * 16);
    fetch(src, dst);
    const auto want = passes("the processor", nullptr, [&](std::vector<float>& o) { o = plain; });
    // It frees memory that the system's library got from the host's malloc, but only
    // while it looks at the graphics cards, which this machine may not have.
    // Asked after a render, because the depth map opens in the background.
    const std::string file = argv[1], runtime = file.substr(0, file.rfind('/')) + "/../Resources/libonnxruntime.so";
    for (const char* n : {"malloc", "free"}) check(calls(runtime.c_str(), n) == dlsym(RTLD_DEFAULT, n), std::string("the depth map uses the host's ") + n);
    auto same = [&](const std::vector<std::vector<float>>& got, const std::string& on) {
        for (size_t k = 0; k < got.size(); k++) {
            double d = 0;
            for (size_t i = 0; i < img.size(); i++) d += std::fabs(got[k][i] - want[k][i]);
            if (k == 4) check(got[4] != got[0], "an anamorphic lens looks different on " + on);
            check(d / img.size() < 2e-3, on + " agrees with the processor: " + std::to_string(d / img.size()));
        }
    };

    GpuHost cl;
    if (cl.queue) {
        cl_mem a = cl.make(img.data(), bytes), b = cl.make(nullptr, bytes);
        Picture ga, gb;
        setPicture(ga, a, W, H, W * 16); setPicture(gb, b, W, H, W * 16);
        fetch(ga, gb);
        same(passes("OpenCL", cl.queue, [&](std::vector<float>& o) { cl.get(o.data(), b, bytes); }), "OpenCL");
    } else std::puts("no OpenCL here");
    CudaHost cu;
    if (cu.stream) {
        void *a = cu.buffer(img.data(), bytes), *b = cu.buffer(nullptr, bytes);
        Picture ga, gb;
        setPicture(ga, a, W, H, W * 16); setPicture(gb, b, W, H, W * 16);
        fetch(ga, gb);
        h.cuda = true;
        same(passes("CUDA", cu.stream, [&](std::vector<float>& o) { cu.sync(cu.stream); cu.down(o.data(), reinterpret_cast<CudaHost::Ptr>(b), bytes); }), "CUDA");
    } else std::puts("no CUDA card here");
    h.destroy(std::move(e));
    const int bad = report();
    std::fflush(stdout);
    _exit(bad);      // drivers may still use this malloc while they shut down
}
