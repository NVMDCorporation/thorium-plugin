// The photo version without its window: files, colors, sizes, memory.
// photo_tests [files | sizes]     or, to try things by hand:
// photo_tests copy in out | run in out [longest] [id=value...] [depth=folder]
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>

#include "check.h"
#include "darkroom.h"
#include "depth.h"
#include "looks.h"
#include "scene.h"

using namespace photo;
namespace fs = std::filesystem;

namespace {

size_t idOf(const std::string& id) {
    const int i = panel::indexOf(id);
    if (i < 0) { std::cerr << "no control " << id << "\n"; std::exit(2); }
    return size_t(i);
}
void set(panel::Values& v, const std::string& id, double x) { v[idOf(id)].x = x; panel::changed(v, int(idOf(id))); }

Picture blank(int w, int h, Sample s, int channels, Kind k) {
    Picture p;
    p.w = w; p.h = h; p.sample = s; p.channels = channels; p.colors = channels < 3 ? 1 : 3; p.kind = k;
    p.data.resize(p.rowBytes() * size_t(h));
    return p;
}
Work scene(int w, int h) {
    std::vector<float> d;
    Work o;
    o.w = w; o.h = h;
    makeScene(o.rgba, d, w, h, w);
    return o;
}
double apart(const Work& a, const Work& b, double* most = nullptr) {
    double sum = 0, top = 0;
    for (size_t i = 0; i < a.rgba.size(); i++) if (i % 4 != 3) { const double d = std::fabs(double(a.rgba[i]) - double(b.rgba[i])); sum += d; top = std::max(top, d); }
    if (most) *most = top;
    return sum / double(a.rgba.size()) * 4 / 3;
}

int byHand(int argc, char** argv) {
    const std::string what = argv[1];
    Picture p = readPicture(argv[2]);
    if (what == "copy") { writePicture(argv[3], p); return 0; }
    int longest = 0;
    panel::Values v = panel::defaults();
    std::shared_ptr<const Depths> d;
    std::string folder;
    for (int i = 4; i < argc; i++) {
        const std::string a = argv[i];
        const size_t e = a.find('=');
        if (e == std::string::npos) longest = std::stoi(a);
        else if (a.substr(0, e) == "depth") folder = a.substr(e + 1);
        else if (a.find(',') != std::string::npos) v[idOf(a.substr(0, e))] = {std::stod(a.substr(e + 1)), std::stod(a.substr(a.find(',') + 1))};
        else set(v, a.substr(0, e), std::stod(a.substr(e + 1)));
    }
    depth::setFolder(folder);
    Darkroom room;
    auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    double t = now();
    auto lap = [&](const char* n) { std::printf("%-10s %.2f s\n", n, now() - t); t = now(); };
    Work w = toWork(p);
    lap("colors");
    if (!folder.empty()) { d = room.depths(toSmall(p, 2560)); lap("depths"); }
    if (longest) { w = toSmall(p, longest); p = blank(w.w, w.h, p.sample, p.channels, p.kind); }
    room.run(Darkroom::lookOf(v), w, d.get(), w);
    lap(room.device().c_str());
    fromWork(w, p);
    writePicture(argv[3], p);
    lap("saved");
    return 0;
}

void files(const fs::path& dir) {
    for (Kind k : {Kind::Tiff, Kind::Png, Kind::Jpeg})
        for (Sample s : {Sample::U8, Sample::U16, Sample::F16, Sample::F32})
            for (int channels : {1, 3, 4})
                for (int turned : {1, 3, 6, 8, 5}) {
                    if (k == Kind::Jpeg && (s != Sample::U8 || channels == 4)) continue;
                    if (k == Kind::Png && s != Sample::U8 && s != Sample::U16) continue;
                    Picture p = blank(203, 97, s, channels, k);
                    fromWork(scene(203, 97), p);
                    if (channels == 4) for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) p.row(y)[(4 * x + 3) * bytesOf(s)] = uint8_t(x + y);
                    if (k == Kind::Tiff) p.turned = turned;
                    p.icc = Screen::displayP3();
                    const fs::path f = dir / "a.bin";
                    for (bool pack : {false, true}) {
                        writePicture(f, p, pack);
                        const Picture q = readPicture(f);
                        const std::string name = "file kind " + std::to_string(int(k)) + ", sample " + std::to_string(int(s)) + ", " + std::to_string(channels) + " channels, turned " + std::to_string(turned);
                        check(q.w == p.w && q.h == p.h && q.channels == (k == Kind::Jpeg ? 3 : p.channels) && q.sample == s && q.icc == p.icc, name);
                        if (k != Kind::Jpeg) check(q.data == p.data, name + ": same pixels");
                        else check(apart(toWork(p), toWork(q)) < 0.01, name + ": close");
                    }
                }
    check(!fs::exists(dir / "a.bin.thorium-part"), "nothing left behind");
    for (const char* bad : {"", "II*\0", "\xFF\xD8\xFF", "\x89PNG\r\n\x1A\n", "hello, this is only some text"}) {
        replaceFile(dir / "bad", Bytes(bad, bad + 28 * (bad[0] == 'h')));
        bool said = false;
        try { readPicture(dir / "bad"); } catch (const Problem&) { said = true; }
        check(said, "a file that is no picture");
    }
    // damage anywhere must end in words, never in a crash
    Picture p = blank(64, 48, Sample::U16, 3, Kind::Tiff);
    fromWork(scene(64, 48), p);
    for (Kind k : {Kind::Tiff, Kind::Png}) for (bool pack : {false, true}) {
        p.kind = k;
        writePicture(dir / "ok", p, pack);
        const Bytes good = readFile(dir / "ok");
        unsigned r = 1;
        for (int i = 0; i < 400; i++) {
            Bytes b = good;
            for (int j = 0; j < 3; j++) { r = r * 1664525u + 1013904223u; const size_t at = (r >> 4) % (j == 1 ? 60 : b.size()); b[j == 2 ? b.size() - 1 - at % 200 : at] = uint8_t(r >> 24); }
            if (i % 5 == 0) b.resize(b.size() * size_t(i) / 400);
            replaceFile(dir / "bad", b);
            try { readPicture(dir / "bad"); } catch (const std::exception&) {}
        }
    }
    check(true, "damaged files");
}

void colors() {
    for (int wide = 0; wide < 2; wide++) {
        Picture p = blank(256, 256, Sample::U16, 3, Kind::Tiff);
        if (wide) p.icc = Screen::displayP3();
        for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++) {
            const uint16_t c[3] = {uint16_t(x * 257), uint16_t(y * 257), uint16_t((x ^ y) * 257)};
            std::memcpy(p.row(y) + 6 * x, c, 6);
        }
        const Work w = toWork(p);
        Picture q = p;
        fromWork(w, q);
        int most = 0;
        for (size_t i = 0; i < p.data.size() / 2; i++) most = std::max(most, std::abs(reinterpret_cast<uint16_t*>(p.data.data())[i] - reinterpret_cast<uint16_t*>(q.data.data())[i]));
        std::printf("colors there and back: off by %d of 65535\n", most);
        check(most <= 8, "colors come back as they were");
        float low = 0;
        for (float v : w.rgba) low = std::min(low, v);
        check(wide ? low < -0.01f : low == 0, "colors outside of sRGB are kept");
    }
    Work g = scene(100, 60);
    Picture bw = blank(100, 60, Sample::U8, 1, Kind::Tiff);
    fromWork(g, bw);
    const Work back = toWork(bw);
    check(back.rgba[0] == back.rgba[1] && back.rgba[1] == back.rgba[2], "black and white stays that way");
}

void sizes() {
    // what the window shows has to be what gets saved
    Darkroom room;
    const Work large = scene(3600, 2400), small = resized(large, 1200, 800);
    Depths d;
    std::vector<float> none;
    d.w = 540; d.h = 360;
    makeScene(none, d.rgba, d.w, d.h, d.w);
    for (const char* look : {"plain", "glow", "blur"}) {
        panel::Values v = panel::defaults();
        if (!std::strcmp(look, "glow")) { set(v, "mGlow", 200); set(v, "useBlur", 0); set(v, "filter1", 1); }
        if (!std::strcmp(look, "plain")) set(v, "useBlur", 0);
        if (!std::strcmp(look, "blur")) { set(v, "blur", 60); set(v, "focus", 75); }
        const panel::Look l = Darkroom::lookOf(v);
        Work a, b;
        room.run(l, small, &d, a);
        room.run(l, large, &d, b);
        const double off = apart(a, resized(b, 1200, 800)), did = apart(a, small);
        std::printf("%s: preview and full size differ by %.4f, the lens changed %.4f\n", look, off, did);
        check(off < 0.006 && off < 0.25 * did, std::string("preview is the full picture, ") + look);
    }
}

void memory(const fs::path& dir) {
    panel::Values v = panel::defaults();
    set(v, "next", 0); set(v, "blur", 42.5); set(v, "filter1", 3); set(v, "addLight", 0);
    v[idOf("light1")] = {0.123456789, 0.87};
    panel::Values back = read(write(v));
    bool same = true;
    for (size_t i = 0; i < v.size(); i++) same = same && std::fabs(v[i].x - back[i].x) < 1e-6 && (panel::controls()[i].type != panel::POINT || std::fabs(v[i].y - back[i].y) < 1e-6);
    check(same, "a look comes back from text");
    check(write(read("blur 1e9\nnonsense\nfilter1 -4\nblah 3\n")) == write([] { auto d = panel::defaults(); d[idOf("blur")] = {100, 100}; return d; }()), "a broken look is made to fit");
    panel::Values other = panel::defaults();
    other[idOf("focusPoint")] = {0.2, 0.3};
    const panel::Values put = onto(other, v);
    check(put[idOf("focusPoint")].x == 0.2 && put[idOf("blur")].x == 42.5, "a look leaves the focus point alone");

    Memory m(dir / "memory", 200000);
    check(m.looks().empty() && m.save("Süß / \"Night\": 50%", v) && m.save("B", other), "save looks");
    check(m.looks().size() == 2 && m.looks()[1] == "Süß / \"Night\": 50%" && m.load(m.looks()[1], back) && write(back) == write(v), "load a look");
    m.remove("B");
    check(m.looks().size() == 1, "remove a look");

    Picture first;
    for (int i = 0; i < 6; i++) {
        Picture before = blank(160, 120, Sample::U16, 3, Kind::Tiff), made = before;
        fromWork(scene(160, 120), before);
        before.data[size_t(i)] ^= 1;
        made.data = before.data;
        for (auto& b : made.data) b = uint8_t(b / 2);
        made.data[size_t(i)] = uint8_t(i);
        m.keep(made, before, v);
        Picture p = made;
        check(m.recall(p, back) && p.data == before.data && write(back) == write(v), "a finished photo opens as it was");
        made.data[1000] ^= 1;
        check(!m.recall(made, back), "a changed one is a new photo");
        made.data[1000] ^= 1;
        if (!i) first = made;
    }
    check(!m.recall(first, back), "the oldest go");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 3) return byHand(argc, argv);
        const fs::path dir = fs::temp_directory_path() / ("thorium-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        const std::string only = argc > 1 ? argv[1] : "";
        if (only.empty() || only == "files") { files(dir); colors(); memory(dir); }
        if (only.empty() || only == "sizes") sizes();
        fs::remove_all(dir);
    } catch (const std::exception& e) {
        std::printf("FAIL  %s\n", e.what());
        return 1;
    }
    return report();
}
