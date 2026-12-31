// Long, random tests of the photo version, for before a release. By hand:
//   photo_stress looks SECONDS SEED DEPTH_FOLDER PHOTO...    random settings on photos
//   photo_stress broken SECONDS SEED PHOTO...                damaged files
//   photo_stress mishaps FOLDER_ON_A_FULL_DISK            full disk, locked folders, links
//   photo_stress shapes DEPTH_FOLDER                         every odd size, thin, tiny and wide
// A failure prints the settings, which photo_tests run can repeat.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

#include "check.h"
#include "darkroom.h"
#include "depth.h"
#include "looks.h"

namespace fs = std::filesystem;
using namespace photo;

static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// what is wrong with a result, or nothing
static std::string wrong(const Work& r) {
    size_t odd = 0, huge = 0;
    double sum = 0;
    for (size_t i = 0; i < r.rgba.size(); i++) {
        if (i % 4 == 3) continue;
        const float f = r.rgba[i];
        if (!std::isfinite(f)) odd++;
        else { if (std::fabs(f) > 64) huge++; sum += f; }
    }
    if (odd) return std::to_string(odd) + " values are not numbers";
    if (huge) return std::to_string(huge) + " values are far too bright";
    if (!std::isfinite(sum)) return "no sum";
    return "";
}

static std::string settings(const panel::Values& v) {
    const panel::Values d = panel::defaults();
    std::string s;
    char b[200];
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i].x == d[i].x && v[i].y == d[i].y) continue;
        const auto& c = panel::controls()[i];
        if (c.type == panel::POINT) std::snprintf(b, sizeof b, " %s=%g,%g", c.id.c_str(), v[i].x, v[i].y);
        else std::snprintf(b, sizeof b, " %s=%g", c.id.c_str(), v[i].x);
        s += b;
    }
    return s;
}

static panel::Values any(std::mt19937& r, int round) {
    panel::Values v = panel::defaults();
    const auto& all = panel::controls();
    auto part = [&] { return double(r() % 10001) / 10000; };
    const double many = round % 3 == 0 ? 1 : round % 3 == 1 ? 0.3 : 0.08;
    for (size_t i = 0; i < all.size(); i++) {
        const auto& c = all[i];
        if (c.id == "footage" || part() > many) continue;
        switch (c.type) {
        case panel::SLIDER: v[i].x = r() % 3 == 0 ? (r() % 2 ? c.lo : c.hi) : c.lo + (c.hi - c.lo) * part(); break;
        case panel::MENU: v[i].x = double(r() % c.options.size()); break;
        case panel::CHECK: v[i].x = r() % 2; break;
        case panel::POINT: v[i] = {part(), part()}; break;
        case panel::HIDDEN: if (c.id == "lightCount") v[i].x = 1 + r() % 8; break;
        default: continue;
        }
        panel::changed(v, int(i));
    }
    // one lens after the other, so that none is left out
    const int next = panel::indexOf("next");
    for (int k = 0; k < round % 150; k++) panel::changed(v, next);
    return v;
}

static void looks(double seconds, unsigned seed, const std::string& folder, int n, char** files) {
    depth::setFolder(folder);
    Darkroom room;
    struct One { Work w; std::shared_ptr<const Depths> d; };
    std::vector<One> photos;
    for (int i = 0; i < n; i++) {
        One o{toSmall(readPicture(files[i]), 420), nullptr};
        o.d = room.depths(o.w);
        check(o.d != nullptr, "a depth map");
        photos.push_back(std::move(o));
    }
    std::mt19937 r(seed);
    const double end = now() + seconds;
    int round = int(seed);
    std::vector<std::string> seen;
    for (; now() < end; round++) {
        const panel::Values v = any(r, round);
        const One& p = photos[r() % photos.size()];
        const panel::Look look = Darkroom::lookOf(v);
        Work out, again;
        room.run(look, p.w, r() % 5 ? p.d.get() : nullptr, out);
        const std::string bad = wrong(out);
        check(bad.empty() && out.w == p.w.w && out.h == p.w.h, (bad + ":" + settings(v)));
        check(write(read(write(v))) == write(v), ("kept as text:" + settings(v)));
        if (std::find(seen.begin(), seen.end(), look.lens->id) == seen.end()) seen.push_back(look.lens->id);
        // the same picture again, and whatever is switched off stays off
        if (round % 7 == 0) { room.run(look, p.w, p.d.get(), again); room.run(look, p.w, p.d.get(), out); check(again.rgba == out.rgba, ("the same twice:" + settings(v))); }
    }
    std::printf("%d looks, %zu lenses, %s\n", round - int(seed), seen.size(), room.device().c_str());
}

static void broken(double seconds, unsigned seed, int n, char** files) {
    std::mt19937 r(seed);
    std::vector<Bytes> all;
    for (int i = 0; i < n; i++) all.push_back(readFile(files[i]));
    const fs::path f = fs::temp_directory_path() / ("thorium-broken-" + std::to_string(seed));
    const fs::path g = f.string() + ".out";
    int read_ = 0, refused = 0, unknown = 0;
    for (const double end = now() + seconds; now() < end;) {
        Bytes b = all[r() % all.size()];
        const int way = int(r() % 5);
        const size_t head = std::min<size_t>(b.size(), 4096);
        if (way == 0) b.resize(r() % b.size());
        if (way == 1) for (int k = 0; k < 8; k++) b[r() % b.size()] = uint8_t(r());
        if (way == 2) for (int k = 0; k < 4; k++) b[r() % head] = uint8_t(r());
        if (way == 3) for (int k = 0; k < 3; k++) b[b.size() - 1 - r() % std::min<size_t>(b.size(), 2048)] = r() % 2 ? 0xff : uint8_t(r());
        if (way == 4) { const size_t at = r() % b.size(), len = std::min<size_t>(b.size() - at, r() % 64); std::fill(b.begin() + long(at), b.begin() + long(at + len), uint8_t(r() % 2 ? 0 : 0xff)); }
        { std::FILE* o = std::fopen(f.string().c_str(), "wb"); std::fwrite(b.data(), 1, b.size(), o); std::fclose(o); }
        try {
            Picture p = readPicture(f);
            read_++;
            const Work w = toSmall(p, 64);
            check(w.w > 0 && w.h > 0, "a size");
            if (double(p.w) * p.h < 4e6) { fromWork(toWork(p), p); writePicture(g, p); }
        } catch (const Problem&) { refused++; }
        catch (const std::bad_alloc&) { refused++; }
        catch (const std::exception& e) { unknown++; std::printf("other problem: %s\n", e.what()); }
    }
    fs::remove(f); fs::remove(g);
    check(unknown == 0, "damaged files are refused in words made for people");
    std::printf("%d read, %d refused\n", read_, refused);
}

// What goes wrong on a disk must leave the photo as it was. FULL is a disk with less than 6 MB free.
static void mishaps(const fs::path& full) {
    auto photo = [](int w, int h, int salt) {
        Picture p; p.w = w; p.h = h; p.data.resize(size_t(w) * size_t(h) * 3);
        for (size_t i = 0; i < p.data.size(); i++) p.data[i] = uint8_t((i * 7919 + size_t(salt)) >> 3);
        return p;
    };
    auto entries = [](const fs::path& d) { int n = 0; for (auto& e : fs::directory_iterator(d)) { (void)e; n++; } return n; };
    auto fails = [&](const fs::path& f, const Picture& p, const char* what) {
        std::string said;
        try { writePicture(f, p); } catch (const Problem& e) { said = e.what(); } catch (const std::exception& e) { said = std::string("?") + e.what(); }
        std::printf("%s: %s\n", what, said.c_str());
        check(!said.empty() && said[0] != '?', what);
    };
    const Picture small = photo(400, 300, 1), big = photo(2000, 1500, 2);
    const fs::path f = full / "a.tif";
    writePicture(f, small);
    const Bytes was = readFile(f);
    fails(f, big, "full disk");
    check(readFile(f) == was && entries(full) == 1, "a full disk leaves the photo alone");
    const fs::path dir = fs::temp_directory_path() / ("thorium-mishaps-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir / "in");
    const fs::path g = dir / "in" / "b.tif";
    writePicture(g, small);
#ifndef _WIN32
    fs::permissions(dir / "in", fs::perms::owner_read | fs::perms::owner_exec);
    fails(g, big, "folder that can't be written to");
    fs::permissions(dir / "in", fs::perms::owner_all);
    check(readFile(g) == was && entries(dir / "in") == 1, "a locked folder leaves the photo alone");
    fs::permissions(g, fs::perms::owner_read);
    writePicture(g, big);
    check(readPicture(g).data == big.data && (fs::status(g).permissions() & fs::perms::owner_write) == fs::perms::none, "a read-only photo stays read-only");
    fs::permissions(g, fs::perms::owner_all);
    fs::create_symlink(g, dir / "link.tif");
    writePicture(dir / "link.tif", small);
    check(fs::is_symlink(dir / "link.tif") && readFile(g) == was, "a link stays a link");
#endif
    fs::remove(g);
    writePicture(g, small);
    check(readFile(g) == was, "a photo deleted meanwhile comes back");
    Bytes two = was;                        // with a second page
    auto le = [&](size_t at) { return size_t(two[at]) | size_t(two[at + 1]) << 8 | size_t(two[at + 2]) << 16 | size_t(two[at + 3]) << 24; };
    if (two.size() % 2) two.push_back(0);
    const size_t first = le(4), end = first + 2 + 12 * (two[first] | size_t(two[first + 1]) << 8), page = two.size();
    for (int i = 0; i < 4; i++) two[end + size_t(i)] = uint8_t(page >> (8 * i));
    for (int b : {1, 0, 254, 0, 4, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}) two.push_back(uint8_t(b));
    replaceFile(g, two);
    check(readPicture(g).layered && !readPicture(f).layered, "pages are noticed");
    keepLayers(g); keepLayers(g);
    check(readFile(dir / "in" / "b Layers.tif") == two && readFile(dir / "in" / "b Layers 2.tif") == two, "the pages are kept beside the photo");
    two[page + 10] = 1;
    replaceFile(g, two);
    check(!readPicture(g).layered, "a preview is no page");
    writePicture(g, readPicture(g));
    check(!readPicture(g).layered, "saved flat");
    fs::remove_all(dir / "in");
    fails(g, small, "folder gone");
    bool said = false;
    try { readPicture(dir); } catch (const Problem&) { said = true; }
    check(said, "a folder is no photo");
    fs::remove_all(dir);
}

static void shapes(const std::string& folder) {
    depth::setFolder(folder);
    Darkroom room;
    std::mt19937 r(5);
    const int sizes[][2] = {{1, 1}, {1, 2}, {2, 1}, {3, 3}, {7, 1}, {1, 900}, {900, 1}, {5, 700}, {700, 5}, {16, 16}, {17, 31}, {33, 64}, {4000, 40}, {40, 4000}, {255, 257}, {511, 513}, {12000, 90}};
    for (auto& s : sizes) {
        Work w{s[0], s[1], std::vector<float>(size_t(s[0]) * size_t(s[1]) * 4)};
        for (auto& f : w.rgba) f = float(r() % 1000) / 1000;
        const auto d = room.depths(w);
        for (int k = 0; k < 12; k++) {
            const panel::Values v = k ? any(r, k * 11) : panel::defaults();
            Work out;
            room.run(Darkroom::lookOf(v), w, d.get(), out);
            const std::string bad = wrong(out);
            check(bad.empty() && out.w == w.w && out.h == w.h, (std::to_string(s[0]) + " x " + std::to_string(s[1]) + ": " + bad + settings(v)));
        }
    }
}

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    try {
        if (what == "looks" && argc > 5) looks(std::stod(argv[2]), unsigned(std::stoul(argv[3])), argv[4], argc - 5, argv + 5);
        else if (what == "broken" && argc > 4) broken(std::stod(argv[2]), unsigned(std::stoul(argv[3])), argc - 4, argv + 4);
        else if (what == "shapes" && argc > 2) shapes(argv[2]);
        else if (what == "mishaps" && argc > 2) mishaps(argv[2]);
        else { std::puts("see the top of photo_stress.cpp"); return 2; }
    } catch (const std::exception& e) { std::printf("FAIL  %s\n", e.what()); return 1; }
    return report();
}
