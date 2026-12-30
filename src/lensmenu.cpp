#include "lensmenu.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace {

struct Shelf { const char *group, *label, *menu; };
const Shelf kShelves[] = {{"Cine", "Cinema", "makerCine"},
                          {"Photo", "Photo", "makerPhoto"},
                          {"Anamorphic", "Anamorphic", "makerAnamorphic"},
                          {"Adapter", "Anamorphic Adapter", "makerAdapter"}};
constexpr int kTypes = 4;

std::string plain(const std::string& s) {
    std::string r;
    for (char c : s) if (std::isalnum(static_cast<unsigned char>(c))) r += c;
    return r;
}
std::string mark(float n) {
    char s[16];
    std::snprintf(s, sizeof s, "%d", int(std::lround(n * 10)));        // no decimal point, which hosts may translate
    std::string t = s;
    if (t.size() < 2) t = "0" + t;
    return t.back() == '0' ? t.substr(0, t.size() - 1) : t.substr(0, t.size() - 1) + "." + t.back();
}
int clampTo(int v, size_t n) { return std::min(std::max(v, 0), int(n) - 1); }

}  // namespace

LensMenus::LensMenus(const LensDb& db, const std::string& firstLens) : db_(db), types_(kTypes) {
    std::map<std::string, Menu> focals;
    for (int t = 0; t < kTypes; t++) types_[size_t(t)].menu = kShelves[t].menu;
    for (auto& f : db.families()) {
        int t = 1;                                       // an unknown group must not lose a lens
        for (int k = 0; k < kTypes; k++) if (f.group == kShelves[k].group) t = k;
        auto& makers = types_[size_t(t)].makers;
        auto m = std::find_if(makers.begin(), makers.end(), [&](const Maker& x) { return x.name == f.maker; });
        if (m == makers.end()) m = makers.insert(m, {f.maker, "", {}});
        Set s{&f, ""};
        if (f.members.size() > 1) {
            // lenses described one by one, rather than a set scaled from one
            const bool own = std::none_of(f.members.begin(), f.members.end(), [&](int i) { return db.lenses()[size_t(i)].id.find('@') != std::string::npos; });
            std::vector<std::string> options;
            s.focalMenu = "mm";
            for (int i : f.members) {
                const Lens& l = db.lenses()[size_t(i)];
                options.push_back(own ? l.focal + " (" + describeLens(l) + ")" : l.focal);
                s.focalMenu += "_" + plain(l.focal);
            }
            if (own) s.focalMenu += "_" + db.lenses()[size_t(f.members[0])].id;
            focals.emplace(s.focalMenu, Menu{s.focalMenu, "Focal Length", options, db.nearest(f, 50)});
        }
        m->sets.push_back(s);
    }
    while (types_.size() > 1 && types_.back().makers.empty()) types_.pop_back();      // a type whose lenses all wait for data
    for (auto& t : types_) {
        if (t.makers.empty()) t.makers.push_back({"None", "", {{&db.families()[0], ""}}});
        std::sort(t.makers.begin(), t.makers.end(), [](const Maker& a, const Maker& b) { return a.name < b.name; });
        for (auto& m : t.makers) if (m.sets.size() > 1) m.menu = "lens" + t.menu.substr(5) + "_" + plain(m.name);
    }

    edition_ = 2166136261u;
    auto count = [&](const std::string& s) { for (char c : s + "|") edition_ = (edition_ ^ unsigned(static_cast<unsigned char>(c))) * 16777619u; };
    for (auto& t : types_) {
        count(t.menu);
        for (auto& m : t.makers) for (auto& s : m.sets) for (int i : s.family->members) count(db.lenses()[size_t(i)].id);
    }
    edition_ = (edition_ ^ (edition_ >> 24)) & 0xFFFFFF;       // fits every kind of control

    Place start;
    find(std::max(0, db.indexOf(firstLens)), start);
    auto described = [&](const Set& s, const std::string& name) {
        // different lenses of one name are described in the focal length menu
        for (int i : s.family->members)
            if (i != s.family->members[0] && db.lenses()[size_t(i)].id.find('@') == std::string::npos && db.lenses()[size_t(s.family->members[0])].id.find('@') == std::string::npos) return name;
        return name + " (" + describeLens(db.lenses()[size_t(s.family->members[size_t(db.nearest(*s.family, 50))])]) + ")";
    };
    menus_.push_back({"lensType", "Lens Type", {}, start.type});
    const int types = int(types_.size());
    for (int t = 0; t < types; t++) menus_[0].options.push_back(kShelves[t].label);
    for (int t = 0; t < types; t++) {
        Menu x{types_[size_t(t)].menu, "Manufacturer", {}, t == start.type ? start.maker : 0};
        for (auto& m : types_[size_t(t)].makers) x.options.push_back(m.sets.size() > 1 ? m.name : described(m.sets[0], m.sets[0].family->name));
        menus_.push_back(x);
    }
    for (int t = 0; t < types; t++)
        for (auto& m : types_[size_t(t)].makers) {
            if (m.menu.empty()) continue;
            Menu x{m.menu, "Lens", {}, &m == &types_[size_t(start.type)].makers[size_t(start.maker)] ? start.set : 0};
            for (auto& s : m.sets) x.options.push_back(described(s, s.family->set));
            menus_.push_back(x);
        }
    if (!set(start).focalMenu.empty()) focals.at(set(start).focalMenu).start = start.focal;
    for (auto& f : focals) menus_.push_back(f.second);
    std::map<std::string, Menu> rings;
    for (auto& l : db.lenses()) {
        const std::string id = irisMenu(l);
        if (id.empty() || rings.count(id)) continue;
        Menu m{id, "Aperture", {}, 0};
        for (float n : l.marks) m.options.push_back((l.tstops ? "T" : "f/") + mark(n) + (m.options.empty() ? " (wide open)" : ""));
        rings.emplace(id, m);
    }
    for (auto& r : rings) menus_.push_back(r.second);
}

bool LensMenus::isMenu(const std::string& id) const {
    return std::any_of(menus_.begin(), menus_.end(), [&](const Menu& m) { return m.id == id; });
}

bool LensMenus::shown(const std::string& id, const Place& p, int lens) const {
    const Type& t = types_[size_t(p.type)];
    return id == "lensType" || id == t.menu || id == t.makers[size_t(p.maker)].menu || id == set(p).focalMenu ||
           (isIris(id) && id == irisMenu(db_.lenses()[size_t(lens)]));
}

LensMenus::Place LensMenus::read(const Get& get) const {
    Place p;
    p.type = clampTo(get("lensType"), types_.size());
    const Type& t = types_[size_t(p.type)];
    p.maker = clampTo(get(t.menu), t.makers.size());
    const Maker& m = t.makers[size_t(p.maker)];
    if (!m.menu.empty()) p.set = clampTo(get(m.menu), m.sets.size());
    if (!set(p).focalMenu.empty()) p.focal = clampTo(get(set(p).focalMenu), set(p).family->members.size());
    return p;
}

void LensMenus::write(const Place& p, const Put& put) const {
    const Type& t = types_[size_t(p.type)];
    put("lensType", p.type);
    put(t.menu, p.maker);
    if (!t.makers[size_t(p.maker)].menu.empty()) put(t.makers[size_t(p.maker)].menu, p.set);
    if (!set(p).focalMenu.empty()) put(set(p).focalMenu, p.focal);
}

bool LensMenus::find(int lens, Place& p) const {
    for (size_t t = 0; t < types_.size(); t++)
        for (size_t m = 0; m < types_[t].makers.size(); m++)
            for (size_t s = 0; s < types_[t].makers[m].sets.size(); s++) {
                auto& in = types_[t].makers[m].sets[s].family->members;
                for (size_t f = 0; f < in.size(); f++)
                    if (in[f] == lens) { p = {int(t), int(m), int(s), int(f)}; return true; }
            }
    return false;
}

LensMenus::Place LensMenus::step(Place p, int by) const {
    auto makers = [&] { return int(types_[size_t(p.type)].makers.size()); };
    auto sets = [&] { return int(types_[size_t(p.type)].makers[size_t(p.maker)].sets.size()); };
    p.set += by;
    if (p.set < 0 || p.set >= sets()) {
        p.maker += by;
        if (p.maker < 0 || p.maker >= makers()) {
            p.type = (p.type + by + int(types_.size())) % int(types_.size());
            p.maker = by > 0 ? 0 : makers() - 1;
        }
        p.set = by > 0 ? 0 : sets() - 1;
    }
    p.focal = 0;
    return p;
}

LensMenus::Place LensMenus::withFocal(Place p, float mm) const {
    p.focal = db_.nearest(*set(p).family, mm > 0 ? mm : 50);
    return p;
}

std::string LensMenus::irisMenu(const Lens& l) {
    if (l.marks.size() < 2) return "";
    std::string id = l.tstops ? "iris_T" : "iris_f";
    for (float n : l.marks) id += (id.size() > 6 ? "_" : "") + std::to_string(int(std::lround(n * 10)));
    return id;
}

float LensMenus::closed(int lens, const Get& get) const {
    const Lens& l = db_.lenses()[size_t(lens)];
    const std::string id = irisMenu(l);
    if (id.empty()) return 0;
    return 2 * std::log2(l.marks[size_t(clampTo(get(id), l.marks.size()))] / l.marks[0]);
}

void LensMenus::keepIris(int from, int to, const Get& get, const Put& put) const {
    if (from < 0 || to < 0 || from == to) return;
    const Lens &a = db_.lenses()[size_t(from)], &b = db_.lenses()[size_t(to)];
    const std::string was = irisMenu(a), now = irisMenu(b);
    if (was.empty() || now.empty() || was == now) return;
    const int i = clampTo(get(was), a.marks.size());
    int best = 0;
    for (size_t k = 1; i > 0 && k < b.marks.size(); k++)         // wide open stays wide open
        if (std::fabs(std::log(b.marks[k] / a.marks[size_t(i)])) < std::fabs(std::log(b.marks[size_t(best)] / a.marks[size_t(i)]))) best = int(k);
    put(now, best);
}

size_t LensMenus::count() const { return db_.families().size(); }
