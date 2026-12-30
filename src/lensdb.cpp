#include <algorithm>
#include "lensdb.h"

#include <cmath>
#include <cstdlib>
#include <locale>
#include <set>
#include <sstream>

extern const char* const kOpticsData;

namespace {

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// Hosts change the C locale, where "0.5" may stop parsing. Never use strtof.
bool number(const std::string& s, float& out) {
    std::istringstream in(s);
    in.imbue(std::locale::classic());
    float v;
    if (!(in >> v) || !in.eof() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool colour(const std::string& s, Rgb& out) {
    if (s.size() != 6 || s.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos) return false;
    long v = std::strtol(s.c_str(), nullptr, 16);
    auto lin = [](int c) { return std::pow(c / 255.0f, 2.2f); };
    out = {lin(int(v >> 16) & 255), lin(int(v >> 8) & 255), lin(int(v) & 255)};
    return true;
}

bool numbers(const std::string& val, float* out, int count, float least) {
    std::istringstream in(val);
    std::string one;
    int n = 0;
    for (float v; std::getline(in, one, ','); out[n++] = v)
        if (n == count || !number(one, v) || v < least || v > 5) return false;
    return n == count;
}

bool apply(Lens& l, const std::string& key, const std::string& val) {
    static const std::map<std::string, float Lens::*> floats = {
        {"round", &Lens::round}, {"squeeze", &Lens::squeeze}, {"size", &Lens::size}, {"rim", &Lens::rim}, {"rimc", &Lens::rimc}, {"arc", &Lens::arc}, {"bubble", &Lens::bubble},
        {"onion", &Lens::onion}, {"swirl", &Lens::swirl}, {"turn", &Lens::turn}, {"lean", &Lens::lean}, {"cat", &Lens::cat}, {"catr", &Lens::catr},
        {"cut", &Lens::cut}, {"cutr", &Lens::cutr}, {"flat", &Lens::flat}, {"hole", &Lens::hole}, {"grow", &Lens::grow}, {"loca", &Lens::loca},
        {"field", &Lens::field}, {"soft", &Lens::soft}, {"coma", &Lens::coma}, {"astig", &Lens::astig},
        {"glow", &Lens::glow}, {"gsize", &Lens::gsize}, {"veil", &Lens::veil}, {"ca", &Lens::ca},
        {"k1", &Lens::k1}, {"k2", &Lens::k2}, {"bow", &Lens::bow}, {"vig", &Lens::vig}, {"vigp", &Lens::vigp},
        {"contrast", &Lens::contrast}, {"breathe", &Lens::breathe}, {"streak", &Lens::streak},
        {"slen", &Lens::slen}, {"ggain", &Lens::ggain}, {"rainbow", &Lens::rainbow}, {"halo", &Lens::halo},
        {"hrad", &Lens::hrad}, {"yellow", &Lens::yellow}, {"green", &Lens::green}, {"coats", &Lens::coats}};
    static const std::map<std::string, Rgb Lens::*> colours = {
        {"edge", &Lens::edge}, {"vcol", &Lens::vcol},
        {"scol", &Lens::scol}, {"gcol", &Lens::gcol}, {"hcol", &Lens::hcol}};
    if (auto f = floats.find(key); f != floats.end()) return number(val, l.*(f->second));
    if (auto c = colours.find(key); c != colours.end()) return colour(val, l.*(c->second));
    float v;
    if (key == "blades") { if (!number(val, v) || v < 0 || v > 40) return false; l.blades = int(v); return true; }
    if (key == "ghosts") { if (!number(val, v) || v < 0 || v > 8) return false; l.ghosts = int(v); return true; }
    if (key == "disc") return numbers(val, l.disc, 8, 0.01f);
    if (key == "fall") return numbers(val, l.fall, 4, 0);
    if (key == "stops") { l.stops = val; return true; }
    if (key == "shape") {
        if (val == "poly") l.shape = 0;
        else if (val == "star") l.shape = 1;
        else if (val == "bean") l.shape = 2;
        else return false;
        return true;
    }
    return false;
}

// The same design at another focal length: longer lenses blur the background more
// and bend, vignette and smear less.
Lens scaled(Lens l, float mm) {
    const float f = mm / l.mm;
    auto k = [&](float p) { return std::min(std::max(std::pow(f, p), 0.35f), 2.2f); };
    l.size *= k(0.8f);
    l.k1 *= k(-0.8f); l.k2 *= k(-0.8f); l.bow *= k(-0.8f);
    l.vig *= k(-0.4f);
    l.field *= k(-0.4f); l.turn *= k(-0.4f); l.lean *= k(-0.4f); l.soft *= k(-0.4f); l.coma *= k(-0.3f); l.ca *= k(-0.3f);
    l.mm = mm;
    for (auto& c : l.closed) c = scaled(c, mm);
    return l;
}

// What closing the iris by 1, 2, 3 and 4 stops leaves of each fault. These are
// the averages of all the designs traced by tools/optics, for the lenses whose
// own design is not known.
struct Fading { const char* name; float Lens::*trait; float left[4]; };
const Fading kFading[] = {
    {"vig", &Lens::vig, {0.50f, 0.25f, 0.17f, 0.15f}},
    {"swirl", &Lens::swirl, {0.60f, 0.30f, 0.18f, 0.14f}}, {"turn", &Lens::turn, {0.70f, 0.50f, 0.35f, 0.25f}}, {"lean", &Lens::lean, {0.70f, 0.50f, 0.35f, 0.25f}},
    {"field", &Lens::field, {0.50f, 0.17f, 0.14f, 0.13f}},
    {"soft", &Lens::soft, {0.80f, 0.40f, 0.23f, 0.16f}}, {"astig", &Lens::astig, {0.93f, 0.60f, 0.25f, 0.05f}},
    {"coma", &Lens::coma, {0.70f, 0.30f, 0.17f, 0.12f}}, {"rim", &Lens::rim, {0.17f, 0.10f, 0.05f, 0.04f}},
    {"loca", &Lens::loca, {0.67f, 0.55f, 0.45f, 0.37f}},
    {"glow", &Lens::glow, {0.65f, 0.45f, 0.38f, 0.35f}},            // haze from the edge of the glass goes, the rest stays
    {"contrast", &Lens::contrast, {0.45f, 0.20f, 0.10f, 0.05f}},    // reviews find it low wide open and back within a stop or two
    {"rimc", &Lens::rimc, {0.40f, 0.10f, 0.05f, 0.04f}}, {"bubble", &Lens::bubble, {0.40f, 0.10f, 0.05f, 0.04f}},
    {"arc", &Lens::arc, {0.70f, 0.30f, 0.17f, 0.12f}}};

// A lens with more contrast than others does not lose it when it closes.
float left(const Fading& f, float value, int stops) {
    return f.trait == &Lens::contrast && value > 0 ? value : value * f.left[stops - 1];
}

Lens faded(Lens l, int stops) {
    l.closed.clear();
    for (auto& f : kFading) l.*(f.trait) = left(f, l.*(f.trait), stops);
    return l;
}

// Marks as engraved: "f1.2,2-16", "T2.3-22" or "none". A range goes on in whole
// stops. In a set, "T1.5/1.5/1.3-22" gives each focal length its own first mark.
bool readMarks(Lens& l, size_t place, size_t count) {
    static const float scale[] = {0.7f, 1, 1.4f, 2, 2.8f, 4, 5.6f, 8, 11, 16, 22, 32, 45};
    l.marks.clear();
    if (l.stops.empty() || l.stops == "none") return true;
    if (l.stops.size() < 2 || (l.stops[0] != 'f' && l.stops[0] != 'T')) return false;
    l.tstops = l.stops[0] == 'T';
    std::istringstream in(l.stops.substr(1));
    std::string part;
    while (std::getline(in, part, ',')) {
        const size_t dash = part.find('-');
        std::string first = part.substr(0, dash), last = dash == std::string::npos ? "" : part.substr(dash + 1);
        if (first.find('/') != std::string::npos) {
            std::istringstream each(first);
            std::vector<std::string> own;
            while (std::getline(each, first, '/')) own.push_back(first);
            if (own.size() != count) return false;
            first = own[place];
        }
        float a, b;
        if (!number(first, a) || a < 0.5f || a > 64 || (!l.marks.empty() && a <= l.marks.back())) return false;
        l.marks.push_back(a);
        if (last.empty()) continue;
        if (!number(last, b) || b <= a) return false;
        for (float s : scale) if (s > a * 1.1f && s <= b * 1.01f) l.marks.push_back(s);
        if (l.marks.back() < b * 0.99f) l.marks.push_back(b);
    }
    return !l.marks.empty();
}

// Lines of "id trait=value .. back=.. front=.. ghost=..", by id.
std::map<std::string, std::string> opticsLines(const std::string& text) {
    std::map<std::string, std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {              // "id+1" is the lens closed one stop
        line = trim(line);
        const size_t sp = line.find(' ');
        if (line.empty() || line[0] == '#' || sp == std::string::npos) continue;
        out[line.substr(0, sp)] = line.substr(sp + 1);
    }
    return out;
}

// "a,b,c;a,b,c" as rows of numbers.
bool table(const std::string& s, size_t wide, std::vector<std::vector<float>>& rows) {
    std::istringstream in(s);
    std::string row, cell;
    while (std::getline(in, row, ';')) {
        std::istringstream cells(row);
        std::vector<float> r;
        while (std::getline(cells, cell, ',')) {
            float v;
            if (!number(cell, v)) return false;
            r.push_back(v);
        }
        if (r.size() != wide) return false;
        rows.push_back(r);
    }
    return !rows.empty();
}

// The tracing knows how the reflections differ from each other, but not the maker's
// coating recipe. Where the colour of a lens's flares is documented, their average gets it.
void matchFlares(std::vector<Optics::Ghost>& ghosts, Rgb wanted) {
    float Rgb::*const part[] = {&Rgb::r, &Rgb::g, &Rgb::b};
    float sum[3] = {}, all = 0, want = 0;
    for (int i = 0; i < 3; i++) {
        for (auto& g : ghosts) sum[i] += g.light.*part[i] * g.radius;
        all += sum[i]; want += wanted.*part[i];
    }
    for (int i = 0; i < 3 && all > 0 && want > 0; i++) {
        const float k = std::min(std::max((wanted.*part[i] / want) / std::max(sum[i] / all, 1e-4f), 0.15f), 6.0f);
        for (auto& g : ghosts) { g.light.*part[i] *= k; g.corner.*part[i] *= k; }
    }
}

bool applyOptics(Lens& l, const std::string& line, bool ownFlares = false) {
    Lens o = l;
    auto light = std::make_shared<Optics>();
    std::istringstream in(line);
    std::string t;
    while (in >> t) {
        const size_t eq = t.find('=');
        if (eq == std::string::npos) return false;
        const std::string key = t.substr(0, eq), val = t.substr(eq + 1);
        std::vector<std::vector<float>> rows;
        if (key == "back" || key == "front") {
            if (!table(val, 3, rows) || rows.size() != 16) return false;
            for (auto& r : rows) light->disc[key == "front"].push_back({r[0], r[1], r[2]});
        } else if (key == "ghost") {
            if (!table(val, 9, rows)) return false;
            for (auto& r : rows) light->ghosts.push_back({r[0], r[1], {r[2], r[3], r[4]}, {r[5], r[6], r[7]}, r[8]});
        } else if (!apply(o, key, val)) return false;
    }
    if (ownFlares) matchFlares(light->ghosts, l.gcol);
    if (light->disc[0].empty() || light->disc[1].empty()) return false;
    o.optics = light;
    l = o;
    return true;
}

// lamp=x,y,width line=angle,thick,level,colour spot=x,y,width,height,level,colour,hollow
// Places from the centre of the picture and sizes, all / picture width.
bool readFlares(const std::string& s, Flares& out) {
    float lamp[3] = {};
    std::istringstream in(s);
    std::string t;
    while (in >> t) {
        const size_t eq = t.find('=');
        if (eq == std::string::npos) return false;
        const std::string key = t.substr(0, eq);
        std::vector<std::string> v;
        std::string f;
        for (std::istringstream vs(t.substr(eq + 1)); std::getline(vs, f, ',');) v.push_back(f);
        float n[7] = {};
        Rgb light{1, 1, 1};
        const size_t hue = key == "line" ? 3 : key == "spot" ? 5 : 99, count = key == "lamp" ? 3 : key == "line" ? 4 : key == "spot" ? 7 : 0;
        if (!count || v.size() != count) return false;
        for (size_t i = 0; i < count; i++)
            if (i == hue ? !colour(v[i], light) : !number(v[i], n[i])) return false;
        if (key == "lamp") { for (int i = 0; i < 3; i++) lamp[i] = n[i]; if (lamp[0] == 0 || lamp[1] == 0 || lamp[2] <= 0) return false; continue; }
        if (lamp[2] <= 0) return false;
        if (key == "line") { out.lines.push_back({n[0], n[1], n[2] / lamp[2], light}); continue; }
        // as far out as it was, but no further: near the centre a small error in its place would throw it about
        auto place = [](float lampAt, float at) { return std::max(-6.0f, std::min(6.0f, lampAt / (std::fabs(at) < 0.01f ? (at < 0 ? -0.01f : 0.01f) : at))); };
        Flares::Spot o{place(lamp[0], n[0]), place(lamp[1], n[1]), 0, 0, n[4], n[6], light};
        // the lamp's own width is part of what the photo shows
        auto alone = [&](float size, float k) { const float a = 0.5f * size * std::fabs(k), b = 0.5f * lamp[2]; return std::max(std::sqrt(std::max(a * a - b * b, 0.0f)), 0.002f); };
        o.rx = alone(n[2], o.across); o.ry = alone(n[3], o.upright);
        // a lamp of that size spreads its light over the whole spot
        o.level *= std::max(4 * o.rx * o.ry / (lamp[2] * lamp[2]), 1.0f);
        out.spots.push_back(o);
    }
    return !out.lines.empty() && out.spots.size() <= 16;
}

bool applyFilter(Filter& f, const std::string& key, const std::string& val) {
    static const std::map<std::string, float Filter::*> floats = {
        {"amount", &Filter::amount}, {"size", &Filter::size}, {"spread", &Filter::spread}, {"wash", &Filter::wash},
        {"contrast", &Filter::contrast}, {"desat", &Filter::desat}, {"gain", &Filter::gain}, {"length", &Filter::length}};
    static const std::map<std::string, Rgb Filter::*> colours = {
        {"color", &Filter::color}, {"scol", &Filter::scol}, {"tint", &Filter::tint}, {"grad", &Filter::grad}};
    if (auto i = floats.find(key); i != floats.end()) return number(val, f.*(i->second));
    if (auto c = colours.find(key); c != colours.end()) return colour(val, f.*(c->second));
    float v;
    if (key == "lines" && number(val, v) && v >= 0 && v <= 4) { f.lines = int(v); return true; }
    return false;
}

}  // namespace

bool LensDb::parse(const std::string& text, std::vector<std::string>* errors, const char* optics) {
    std::set<std::string> used;
    const std::map<std::string, std::string> designs = opticsLines(optics ? optics : kOpticsData);
    std::map<std::string, Lens> families;
    std::vector<Lens> out;
    std::istringstream in(text);
    std::string line;
    int n = 0;
    auto fail = [&](const std::string& why) {
        if (errors) errors->push_back("line " + std::to_string(n) + ": " + why);
    };
    std::map<std::string, std::string> measured;     // traits by id
    std::set<std::string> waiting;
    std::map<std::string, std::vector<std::pair<float, std::shared_ptr<const Flares>>>> flares;     // by id, with the focal length
    for (std::istringstream all(text); std::getline(all, line);) {
        if (line.rfind("@flare", 0) == 0) {
            std::istringstream fs(line.substr(6));
            std::string id, rest;
            std::getline(fs, id, '|');
            std::getline(fs, rest, '|');
            id = trim(id);
            const size_t at = id.find('@');
            float focal = 0;
            auto f = std::make_shared<Flares>();
            if ((at != std::string::npos && !number(id.substr(at + 1), focal)) || !readFlares(rest, *f)) { fail("bad flares for '" + id + "'"); continue; }
            flares[id.substr(0, at)].push_back({focal, f});
            continue;
        }
        const bool numbers = line.rfind("@measured", 0) == 0;
        if (!numbers && line.rfind("@waiting", 0) != 0) continue;
        std::istringstream fs(line.substr(line.find(' ') + 1));
        std::string ids, rest, id;
        std::getline(fs, ids, '|');
        std::getline(fs, rest, '|');
        for (std::istringstream each(ids); each >> id;)
            if (numbers) measured[id] += " " + rest;
            else waiting.insert(id);
    }
    std::string mm;                                  // the set, when the line has one
    auto traits = [&](Lens& l, const std::string& s) {
        std::istringstream ts(s);
        std::string t;
        while (ts >> t) {
            size_t eq = t.find('=');
            if (t.rfind("mm=", 0) == 0) { mm = t.substr(3); continue; }
            if (eq == std::string::npos || !apply(l, t.substr(0, eq), t.substr(eq + 1))) fail("bad trait '" + t + "'");
        }
    };
    while (std::getline(in, line)) {
        n++;
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("@measured", 0) == 0 || line.rfind("@waiting", 0) == 0 || line.rfind("@flare", 0) == 0) continue;
        if (line.rfind("@family", 0) == 0) {
            std::istringstream fs(line.substr(7));
            std::string name, rest, first;
            fs >> name;
            std::getline(fs, rest);
            rest = trim(rest);
            Lens l;
            if (rest.rfind("base=", 0) == 0) {
                size_t sp = rest.find_first_of(" \t");
                std::string base = rest.substr(5, sp == std::string::npos ? sp : sp - 5);
                auto it = families.find(base);
                if (it == families.end()) fail("unknown family '" + base + "'");
                else l = it->second;
                rest = sp == std::string::npos ? "" : rest.substr(sp);
            }
            traits(l, rest);
            families[name] = l;
            continue;
        }
        std::vector<std::string> col;
        std::istringstream cs(line);
        std::string c;
        while (std::getline(cs, c, '|')) col.push_back(trim(c));
        if (col.size() < 4 || col[0].empty() || col[1].empty()) { fail("expected id | name | group | family | traits"); continue; }
        auto fam = families.find(col[3]);
        if (fam == families.end()) { fail("unknown family '" + col[3] + "'"); continue; }
        bool dup = false;
        for (auto& o : out) dup |= o.id == col[0];
        if (dup) { fail("id '" + col[0] + "' is used twice"); continue; }
        Lens l = fam->second;
        l.id = col[0];
        l.group = col[2];
        size_t slash = col[1].find('/');
        // "Maker > Set/focal". A ~ in front keeps the maker out of the full name.
        const std::string named = trim(col[1].substr(0, slash));
        const size_t arrow = named.find('>');
        l.maker = arrow == std::string::npos ? named : trim(named.substr(0, arrow));
        l.set = arrow == std::string::npos ? named : trim(named.substr(arrow + 1));
        const bool apart = l.maker[0] == '~' || arrow == std::string::npos;
        if (l.maker[0] == '~') l.maker = trim(l.maker.substr(1));
        l.family = apart ? l.set : l.maker + " " + l.set;
        if (l.maker.empty() || l.set.empty()) { fail("expected Maker > Lens"); continue; }
        if (slash != std::string::npos) {
            l.focal = trim(col[1].substr(slash + 1));
            if (size_t e = l.focal.find("mm"); e == std::string::npos || !number(l.focal.substr(0, e), l.mm)) fail("expected a focal length after /");
        }
        mm.clear();
        if (col.size() > 4) traits(l, col[4]);
        if (auto f = flares.find(l.id); f != flares.end()) {     // words for the colour that was seen
            const size_t star = mm.find('*'), from = star == std::string::npos ? 0 : mm.rfind(',', star) + 1;
            float at = 0, least = 1e9f;
            if (star != std::string::npos) number(mm.substr(from, star - from), at);
            for (auto& x : f->second) {
                const float d = x.first > 0 && at > 0 ? std::fabs(std::log(at / x.first)) : 0;
                if (d < least) { least = d; l.scol = x.second->lines[0].light; }
            }
        }
        l.words = describeLens(l);
        const bool ownFlares = col.size() > 4 && col[4].find("gcol=") != std::string::npos;
        auto trace = [&](Lens& x) {                  // what its design says, wide open and closed
            if (auto d = designs.find(x.id); d != designs.end() && !applyOptics(x, d->second, ownFlares)) fail("bad optics for '" + x.id + "'");
            x.closed.clear();
            const Lens hand = x;
            for (int s = 1; s <= 4; s++) {
                Lens c = faded(hand, s);
                if (auto d = designs.find(x.id + "+" + std::to_string(s)); x.optics && d != designs.end()) {
                    c = hand;
                    c.glow = faded(hand, s).glow;
                    c.contrast = faded(hand, s).contrast;
                    if (!applyOptics(c, d->second)) fail("bad optics for '" + x.id + "'");
                    auto both = std::make_shared<Optics>(*c.optics);
                    both->ghosts = x.optics->ghosts;
                    c.optics = both;
                }
                x.closed.push_back(c);
            }
            // what was measured on the real lens wins over both
            if (auto m = measured.find(x.id); m != measured.end()) {
                const float vig = x.vig;
                traits(x, m->second);
                for (size_t s = 0; s < x.closed.size(); s++) {
                    float falloff = x.optics && vig > 0 ? std::min(x.closed[s].vig / vig, 1.0f) : kFading[0].left[s];
                    if (x.fall[0] > 0) falloff = x.fall[s];
                    traits(x.closed[s], m->second);
                    for (auto& f : kFading) if (m->second.find(" " + std::string(f.name) + "=") != std::string::npos) x.closed[s].*(f.trait) = f.trait == &Lens::vig ? x.vig * falloff : left(f, x.*(f.trait), int(s) + 1);
                    // what a small iris leaves is the natural falloff, which starts early
                    if (m->second.find(" vigp=") != std::string::npos) x.closed[s].vigp = 1.1f + (x.vigp - 1.1f) * kFading[0].left[s];
                }
                x.drawn = m->second.find(" rim=") != std::string::npos || x.disc[0] > 0;
                for (auto& c : x.closed) c.drawn = x.drawn;
                used.insert(x.id);
            }
        };
        trace(l);
        std::vector<std::pair<std::string, float>> set;
        std::istringstream ms(mm);
        std::string f;
        while (std::getline(ms, f, ',')) {
            const bool ref = !f.empty() && f.back() == '*';
            if (ref) f.pop_back();
            float v;
            if (!number(f, v) || v < 1) { fail("bad focal length '" + f + "'"); continue; }
            if (ref) { l.mm = v; l.focal = f + "mm"; }
            set.push_back({f, v});
        }
        if (!set.empty() && l.mm <= 0) { fail("mm needs a * after the focal length the traits describe"); set.clear(); }
        l.name = l.family + (l.focal.empty() ? "" : " " + l.focal);
        for (size_t i = 0; i < std::max<size_t>(set.size(), 1); i++)
            if ((set.empty() || set[i].second == l.mm) && !readMarks(l, i, std::max<size_t>(set.size(), 1))) fail("bad stops '" + l.stops + "'");
        out.push_back(l);
        for (auto& x : set)
            if (x.second != l.mm) {
                Lens o = scaled(l, x.second);
                o.words.clear();
                o.id = l.id + "@" + x.first;
                o.focal = x.first + "mm";
                o.name = l.family + " " + o.focal;
                if (designs.count(o.id) || measured.count(o.id)) trace(o);    // has a design or measurements of its own
                readMarks(o, size_t(&x - set.data()), set.size());
                out.push_back(o);
            }
    }
    if (out.empty()) return false;
    n = 0;
    for (auto& m : measured) if (!used.count(m.first)) fail("measurements for '" + m.first + "', which is no lens");
    for (auto& f : flares) {                         // each focal length gets the photo closest to it
        bool any = false;
        for (auto& l : out) {
            if (l.id != f.first && l.id.rfind(f.first + "@", 0) != 0) continue;
            any = true;
            float least = 1e9f;
            for (auto& x : f.second) {
                const float d = x.first > 0 && l.mm > 0 ? std::fabs(std::log(l.mm / x.first)) : 0;
                if (d < least) { least = d; l.flares = x.second; }
            }
        }
        if (!any) fail("flares for '" + f.first + "', which is no lens");
    }
    for (auto& id : waiting) {
        bool any = false;
        for (auto& l : out) if (l.id == id || l.id.rfind(id + "@", 0) == 0) l.waiting = any = true;
        if (!any) fail("'" + id + "' waits for data, but is no lens");
    }
    lenses_ = std::move(out);
    families_.clear();
    for (size_t i = 0; i < lenses_.size(); i++) {
        if (lenses_[i].waiting) continue;
        auto f = std::find_if(families_.begin(), families_.end(), [&](const Family& x) { return x.name == lenses_[i].family && x.group == lenses_[i].group; });
        if (f == families_.end()) f = families_.insert(f, {lenses_[i].family, lenses_[i].group, lenses_[i].maker, lenses_[i].set, {}});
        f->members.push_back(int(i));
    }
    for (auto& f : families_)
        std::stable_sort(f.members.begin(), f.members.end(), [&](int a, int b) { return lenses_[size_t(a)].mm < lenses_[size_t(b)].mm; });
    return true;
}

int LensDb::nearest(const Family& f, float mm) const {
    int best = int(f.members.size() / 2);
    if (mm <= 0) return best;
    float d = 1e9f;
    for (size_t i = 0; i < f.members.size(); i++) {
        float e = std::fabs(std::log(std::max(lenses_[size_t(f.members[i])].mm, 1.0f) / mm));
        if (e < d) { d = e; best = int(i); }
    }
    return best;
}

int LensDb::indexOf(const std::string& id) const {
    for (size_t i = 0; i < lenses_.size(); i++)
        if (lenses_[i].id == id) return int(i);
    return -1;
}

bool FilterDb::parse(const std::string& text, std::vector<std::string>* errors) {
    std::vector<Filter> out;
    std::istringstream in(text);
    std::string line;
    int n = 0;
    auto fail = [&](const std::string& why) {
        if (errors) errors->push_back("line " + std::to_string(n) + ": " + why);
    };
    while (std::getline(in, line)) {
        n++;
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> col;
        std::istringstream cs(line);
        std::string c;
        while (std::getline(cs, c, '|')) col.push_back(trim(c));
        if (col.size() < 5 || col[0].empty() || col[1].empty()) { fail("expected id | name | group | kind | traits"); continue; }
        bool dup = false;
        for (auto& o : out) dup |= o.id == col[0];
        if (dup) { fail("id '" + col[0] + "' is used twice"); continue; }
        Filter f;
        f.id = col[0]; f.name = col[1]; f.group = col[2]; f.kind = col[3];
        std::istringstream ts(col[4]);
        std::string t;
        while (ts >> t) {
            size_t eq = t.find('=');
            if (eq == std::string::npos || !applyFilter(f, t.substr(0, eq), t.substr(eq + 1))) fail("bad trait '" + t + "'");
        }
        out.push_back(f);
    }
    if (out.empty()) return false;
    filters_ = std::move(out);
    return true;
}

int FilterDb::indexOf(const std::string& id) const {
    for (size_t i = 0; i < filters_.size(); i++)
        if (filters_[i].id == id) return int(i);
    return -1;
}

Rgb glassColour(const Lens& l, bool corner) {
    // Old glass turns yellow: it takes blue and leaves red and green nearly alike.
    // One layer of coating lets most green through, less red and least blue. Light
    // that comes in at an angle moves that towards blue, so corners are cooler.
    const float red = corner ? 0.0047f : 0.0024f, blue = corner ? 0.0010f : 0.0050f;
    Rgb c{std::exp(0.1f * l.yellow - red * l.coats - l.green), 1, std::exp(-l.yellow - blue * l.coats - l.green)};
    if (corner) c = {c.r * l.edge.r, c.g * l.edge.g, c.b * l.edge.b};
    return c;
}

Lens closeIris(const Lens& l, float stops) {
    if (stops <= 0 || l.closed.size() < 4) return l;
    const int i = std::min(int(stops), 3);
    const float t = std::min(stops - i, 1.0f);
    const Lens &a = i ? l.closed[size_t(i - 1)] : l, &b = l.closed[size_t(i)];
    auto mix = [&](float x, float y) { return x + (y - x) * t; };
    Lens o = a;
    o.closed.clear();
    for (auto& f : kFading) o.*(f.trait) = mix(a.*(f.trait), b.*(f.trait));
    o.vigp = mix(a.vigp, b.vigp);
    if (a.optics && b.optics) {
        auto light = std::make_shared<Optics>(*a.optics);
        for (int side = 0; side < 2; side++)
            for (size_t r = 0; r < light->disc[side].size(); r++) {
                const Rgb y = b.optics->disc[side][r];
                Rgb& x = light->disc[side][r];
                x = {mix(x.r, y.r), mix(x.g, y.g), mix(x.b, y.b)};
            }
        o.optics = light;
    }
    // from four stops on only the width of the light cone matters
    const float beyond = std::exp2(-0.5f * std::max(stops - 4, 0.0f));
    o.field *= beyond; o.turn *= beyond; o.lean *= beyond; o.soft *= beyond; o.coma *= beyond;
    o.opening = std::exp2(-0.5f * stops);
    o.size *= o.opening;
    // the barrel stays as it is, so against a smaller iris it is wider and moves further
    o.cat = l.cat / o.opening; o.catr = l.catr / o.opening;
    o.cut = l.cut / o.opening; o.cutr = l.cutr / o.opening;
    if (l.grow < 0) o.grow = std::min((1 + l.grow) / o.opening - 1, 0.0f);
    o.flat = 1 - (1 - l.flat) / o.opening;
    o.hole = std::min(l.hole / o.opening, 0.95f);
    o.round = l.round * o.opening;                  // the blades keep their curve, so a smaller hole has straighter sides
    return o;
}

std::string describeLens(const Lens& l) {
    if (!l.words.empty()) return l.words;
    struct Word { float score; std::string text; };
    std::vector<Word> w;
    // 1 is "just worth mentioning", so different traits can be compared
    auto add = [&](float score, const std::string& text) { if (score >= 1) w.push_back({score, text}); };
    auto hue = [](Rgb c) -> std::string {
        if (c.b >= c.r) return c.r > c.g * 1.02f ? "violet" : "blue";
        return c.r > c.b * 1.25f ? "amber" : "pale";
    };
    add(l.k1 / 0.12f, l.k1 > 0.3f ? "fisheye" : "bent edges");
    add(l.streak / 0.6f, hue(l.scol) + " streaks");
    add(std::max(l.swirl / 0.75f, (l.turn - l.lean) / 50), "swirly");
    add(l.rim / 0.6f, "bubbles");
    add(-l.rim / 0.3f, "creamy");
    if (l.hole > 0) add(1.9f, "donut blur");
    if (l.shape == 1) add(1.6f, "star blur");
    if (l.shape == 2) add(1.6f, "half-moon blur");
    if (l.blades == 3) add(1.6f, "triangle blur");
    add(l.rainbow / 0.65f, "rainbow flares");
    add(l.glow / 0.21f, "glowy");
    add(std::max(l.veil / 0.055f, -l.contrast / 0.048f), "hazy");
    add(l.contrast / 0.016f, "punchy");
    add(l.coma / 5.0f, "winged lights");
    add(l.soft / 6.5f, "soft edges");
    add(l.vig / 1.0f, "dark corners");
    add(l.ghosts * l.ggain / 5.0f, "flares");
    add(l.yellow / 0.2f, "warm");
    add(-l.yellow / 0.025f, "cool");
    std::stable_sort(w.begin(), w.end(), [](const Word& a, const Word& b) { return a.score > b.score; });
    std::string s;
    for (size_t i = 0; i < w.size() && i < 3; i++) s += (i ? ", " : "") + w[i].text;
    return s.empty() ? "gentle" : s;
}
