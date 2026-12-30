// render LENS_FILE LENS_ID in.pfm out.pfm [depth.pfm] [key=value ...]
// filter=ID fstrength=1 filter2=ID angle= gradpos= diopter=1 add glass in front (reads filters.txt beside LENS_FILE).
// Renders one picture through a lens, for looking at. PFM is 32-bit RGB.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

#include "gpuhost.h"
#include "engine.h"

static bool readPfm(const char* f, std::vector<float>& rgba, int& w, int& h) {
    std::ifstream in(f, std::ios::binary);
    std::string m; float s;
    if (!(in >> m >> w >> h >> s) || m != "PF") return false;
    in.get();
    std::vector<float> rgb(size_t(w) * h * 3);
    in.read(reinterpret_cast<char*>(rgb.data()), std::streamsize(rgb.size() * 4));
    rgba.resize(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; i++) {
        for (int c = 0; c < 3; c++) rgba[i * 4 + c] = rgb[i * 3 + c];
        rgba[i * 4 + 3] = 1;
    }
    return bool(in);
}

int main(int argc, char** argv) {
    if (argc < 5) { std::cerr << "usage: render lenses.txt id in.pfm out.pfm [depth.pfm] [key=value...]\n"; return 2; }
    std::ifstream lf(argv[1]);
    std::stringstream ss; ss << lf.rdbuf();
    LensDb db; std::vector<std::string> err;
    db.parse(ss.str(), &err);
    for (auto& e : err) std::cerr << e << "\n";
    FilterDb fdb;
    {
        std::string p = argv[1];
        std::ifstream ff(p.substr(0, p.find_last_of('/') + 1) + "filters.txt");
        std::stringstream fs; fs << ff.rdbuf();
        fdb.parse(fs.str(), &err);
    }
    int li = db.indexOf(argv[2]);
    std::vector<float> src, dep;
    int w, h, dw = 0, dh = 0;
    if (li < 0 || !readPfm(argv[3], src, w, h)) { std::cerr << "no lens or picture\n"; return 2; }
    Settings s;
    bool useCl = false, hasDepth = false;
    for (int i = 5; i < argc; i++) {
        std::string a = argv[i];
        size_t eq = a.find('=');
        if (eq == std::string::npos) { hasDepth = readPfm(argv[i], dep, dw, dh); continue; }
        if (a.rfind("filter", 0) == 0) {
            int slot = a[6] == '2', f = fdb.indexOf(a.substr(eq + 1));
            if (f < 0) { std::cerr << "no filter " << a << "\n"; return 2; }
            s.filters[slot].filter = &fdb.filters()[size_t(f)];
            if (s.filters[slot].strength == 0) s.filters[slot].strength = 1;
            continue;
        }
        std::string k = a.substr(0, eq); float v = std::strtof(a.c_str() + eq + 1, nullptr);
        if (k == "strength") s.strength = v; else if (k == "blur") s.blur = v; else if (k == "focus") s.focus = v;
        else if (k == "range") s.focusRange = v; else if (k == "transfer") s.transfer = int(v); else if (k == "draft") s.draft = v > 0;
        else if (k == "view") s.view = int(v); else if (k == "skin") s.skin = v; else if (k == "flare") s.flareThreshold = v;
        else if (k == "hi") s.highlights = v; else if (k == "cl") useCl = v > 0; else if (k == "cx") s.centreX = v;
        else if (k == "fstrength") s.filters[0].strength = v; else if (k == "angle") s.starAngle = s.gradAngle = v;
        else if (k == "flaremode") s.flareMode = int(v); else if (k == "hue") s.flareHue = v; else if (k == "slen") s.streakLength = v;
        else if (k == "light") {                 // light=x,y,size,kind,gain,warm,reach
            Light& l = s.lights[s.lightCount++ % kLights];
            float kind = 0;
            std::sscanf(a.c_str() + eq + 1, "%f,%f,%f,%f,%f,%f,%f", &l.x, &l.y, &l.size, &kind, &l.gain, &l.warm, &l.reach);
            l.kind = int(kind);
        }
        else if (k == "gradpos") s.gradPos = v; else if (k == "diopter") s.diopter = v > 0; else if (k == "dfocus") s.diopterFocus = v; else if (k == "rmdist") s.rmDist = v; else if (k == "ghost") s.mGhost = v; else if (k == "streak") s.mStreak = v;
        else { std::cerr << "unknown " << k << "\n"; return 2; }
    }
    Found found[kLights];
    std::vector<float> dst(src.size());
    auto t0 = std::chrono::steady_clock::now();
    const size_t n = src.size() * 4;
    if (useCl) {
        GpuHost cl;
        Workspace ws(cl.backend());
        auto a = cl.make(src.data(), n), b = cl.make(nullptr, n);
        DepthMap d;
        if (hasDepth) d = {cl.make(dep.data(), dep.size() * 4), dw, dh, dw};
        renderLens(ws, db.lenses()[size_t(li)], s, w, h, {a, w}, {b, w}, hasDepth ? &d : nullptr, found);
        cl.get(dst.data(), b, n);
    } else {
        Workspace ws(makeCpuBackend());
        DepthMap d{dep.data(), dw, dh, dw};
        renderLens(ws, db.lenses()[size_t(li)], s, w, h, {src.data(), w}, {dst.data(), w}, hasDepth ? &d : nullptr, found);
    }
    std::cerr << argv[2] << " " << std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() << " s\n";
    for (int i = 0; i < s.lightCount && i < kLights; i++) std::cerr << "light " << found[i].x << " " << found[i].y << " " << found[i].sure << "\n";
    std::ofstream out(argv[4], std::ios::binary);
    out << "PF\n" << w << " " << h << "\n-1.0\n";
    for (size_t i = 0; i < dst.size(); i += 4) out.write(reinterpret_cast<char*>(&dst[i]), 12);
}
