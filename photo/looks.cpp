#include "looks.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <locale>
#include <set>
#include <sstream>

namespace photo {

namespace fs = std::filesystem;

std::string write(const panel::Values& v) {
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s.precision(9);
    const auto& all = panel::controls();
    for (size_t i = 0; i < all.size(); i++) {
        const auto t = all[i].type;
        if (t == panel::SLIDER || t == panel::CHECK || t == panel::MENU || t == panel::HIDDEN) s << all[i].id << ' ' << v[i].x << '\n';
        else if (t == panel::POINT) s << all[i].id << ' ' << v[i].x << ' ' << v[i].y << '\n';
    }
    return s.str();
}

panel::Values read(const std::string& text) {
    panel::Values v = panel::defaults();
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream s(line);
        s.imbue(std::locale::classic());
        std::string id;
        double x, y;
        if (!(s >> id >> x)) continue;
        const int i = panel::indexOf(id);
        if (i < 0) continue;
        const panel::Control& c = panel::controls()[size_t(i)];
        auto fit = [&](double n) { return std::min(std::max(n, c.lo), c.hi); };
        v[size_t(i)].x = fit(x);
        v[size_t(i)].y = s >> y ? fit(y) : v[size_t(i)].x;
    }
    return v;
}

panel::Values onto(const panel::Values& photo, const panel::Values& look) {
    panel::Values v = look;
    for (const char* id : {"focusPoint", "view", "splitPos", "showDepth"}) { const size_t i = size_t(panel::indexOf(id)); v[i] = photo[i]; }
    return v;
}

fs::path Memory::file(const std::string& look) const {
    std::string safe;                                       // letters and digits as they are, the rest as numbers
    for (unsigned char c : look) {
        char code[8];
        std::snprintf(code, sizeof code, "%%%02X", c);
        safe += std::isalnum(c) || c == ' ' || c == '-' ? std::string(1, char(c)) : std::string(code);
    }
    return folder_ / "Looks" / fs::u8path(safe + ".txt");
}

std::vector<std::string> Memory::looks() const {
    std::vector<std::string> out;
    std::error_code e;
    for (auto& f : fs::directory_iterator(folder_ / "Looks", e)) {
        if (f.path().extension() != ".txt") continue;
        const std::string safe = f.path().stem().u8string();
        std::string name;
        for (size_t i = 0; i < safe.size(); i++) {
            unsigned c;
            if (safe[i] == '%' && i + 2 < safe.size() && std::sscanf(safe.c_str() + i + 1, "%2X", &c) == 1) { name += char(c); i += 2; }
            else name += safe[i];
        }
        out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}
bool Memory::save(const std::string& name, const panel::Values& v) {
    std::error_code e;
    fs::create_directories(folder_ / "Looks", e);
    std::ofstream f(file(name), std::ios::binary);
    f << write(v);
    f.close();
    return bool(f);
}
bool Memory::load(const std::string& name, panel::Values& v) const {
    std::ifstream f(file(name), std::ios::binary);
    if (!f) return false;
    std::ostringstream s;
    s << f.rdbuf();
    v = read(s.str());
    return true;
}
void Memory::remove(const std::string& name) { std::error_code e; fs::remove(file(name), e); }

void Memory::keep(const Picture& made, const Picture& before, const panel::Values& v) {
    const fs::path to = folder_ / "Finished" / nameOf(made);
    std::error_code e;
    fs::create_directories(to, e);
    Picture bare = before;                                  // only its pixels: the rest is in the photo itself
    bare.extras.reset();
    bare.icc.clear();
    bare.turned = 1;
    bare.kind = Kind::Tiff;
    try {
        writePicture(to / "before.tif", bare, true);
        std::ofstream f(to / "look.txt", std::ios::binary);
        f << write(v);
        f.close();
        if (!f) throw Problem("full");
    } catch (const std::exception&) {
        fs::remove_all(to, e);                              // the photo itself is saved, only reopening is lost
    }
    tidy();
}

bool Memory::recall(Picture& p, panel::Values& v) const {
    std::error_code e;
    if (!fs::exists(folder_ / "Finished", e)) return false;
    const fs::path from = folder_ / "Finished" / nameOf(p);
    std::ifstream f(from / "look.txt", std::ios::binary);
    if (!f) return false;
    try {
        Picture before = readPicture(from / "before.tif");
        if (before.w != p.w || before.h != p.h || before.channels != p.channels || before.sample != p.sample) return false;
        p.data.swap(before.data);
    } catch (const std::exception&) { return false; }
    std::ostringstream s;
    s << f.rdbuf();
    v = read(s.str());
    return true;
}

void Memory::tidy() const {
    struct Old { fs::file_time_type when; uint64_t size; fs::path path; };
    std::vector<Old> all;
    std::error_code e;
    uint64_t sum = 0;
    for (auto& d : fs::directory_iterator(folder_ / "Finished", e)) {
        const uint64_t size = fs::file_size(d.path() / "before.tif", e);
        if (e) continue;
        all.push_back({fs::last_write_time(d.path() / "look.txt", e), size, d.path()});
        sum += size;
    }
    std::sort(all.begin(), all.end(), [](const Old& a, const Old& b) { return a.when < b.when; });
    for (size_t i = 0; i + 1 < all.size() && sum > most_; i++) { fs::remove_all(all[i].path, e); sum -= all[i].size; }
}

}  // namespace photo
