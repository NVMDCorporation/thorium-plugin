#include <algorithm>
#include <array>
#include <cfloat>
#include <clocale>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "check.h"
#include "gpuhost.h"
#include "depth.h"
#include "engine.h"
#include "filterart.h"
#include "scene.h"

extern const char* const kOpticsData;
extern const char* const kLensData;
extern const char* const kFilterData;

using Pic = std::vector<float>;

static Workspace& cpu() { static Workspace w(makeCpuBackend()); return w; }

static Pic render(const Lens& l, const Settings& s, const Pic& in, int w, int h, const Pic* depth = nullptr) {
    Pic out(size_t(w) * h * 4, -77.0f);
    DepthMap d{depth ? const_cast<float*>(depth->data()) : nullptr, w, h, w};
    renderLens(cpu(), l, s, w, h, {const_cast<float*>(in.data()), w}, {out.data(), w}, depth ? &d : nullptr);
    return out;
}
static float maxDiff(const Pic& a, const Pic& b) {
    float m = 0;
    for (size_t i = 0; i < a.size(); i++) { float d = std::fabs(a[i] - b[i]); if (!(d <= m)) m = d; }   // NaN counts
    return m;
}
static size_t apart(const Pic& a, const Pic& b, float limit) {        // pixels that differ by more
    size_t n = 0;
    for (size_t i = 0; i < a.size(); i += 4) {
        float m = 0;
        for (size_t c = i; c < i + 4; c++) { const float d = std::fabs(a[c] - b[c]); if (!(d <= m)) m = d; }
        n += !(m <= limit);
    }
    return n;
}
static bool sane(const Pic& p, float limit = 100) {
    for (float v : p) if (!std::isfinite(v) || std::fabs(v) > limit) return false;
    return true;
}
static Lens plain() { Lens l; l.id = "plain"; return l; }

// every part-th of parts lenses, so that a slow computer can share them out
static void everyLens(const LensDb& db, const FilterDb& fdb, size_t part, size_t parts) {
    const int W = 176, H = 100;
    Pic scene, depth;
    makeScene(scene, depth, W, H, W);
    // ---- every lens, alone and pushed
    for (size_t i = part; i < db.lenses().size(); i += parts) {
        const Lens& l = db.lenses()[i];
        Settings s;
        Pic one = render(l, s, scene, W, H, &depth);
        check(sane(one), l.id + ": clean picture");
        // moving the picture is all or nothing for a pixel difference, so leave geometry out
        s.mDist = s.mBreathe = 0;
        one = render(l, s, scene, W, H, &depth);
        double d1 = 0, d3 = 0;
        for (size_t q = 0; q < one.size(); q++) d1 += std::fabs(one[q] - scene[q]);
        check(d1 / one.size() > 0.002, l.id + ": has a visible effect");
        s.strength = 0.3f;
        Pic low = render(l, s, scene, W, H, &depth);
        for (size_t q = 0; q < one.size(); q++) d3 += std::fabs(low[q] - scene[q]);
        check(d3 < d1, l.id + ": less strength, less effect");
        if (l.marks.size() > 1) {
            s = Settings{};
            s.mDist = s.mBreathe = 0;
            s.closed = 2 * std::log2(l.marks.back() / l.marks[0]);
            Pic closed = render(l, s, scene, W, H, &depth);
            check(sane(closed) && maxDiff(closed, one) > 0.005f, l.id + ": the last mark looks different and clean");
        }
        s = Settings{};
        s.strength = 2;
        check(sane(render(l, s, scene, W, H, &depth)), l.id + ": clean at 200%");
        Params p;
        buildParams(l, s, 3840, 2160, true, p);
        check(p.scale > 0.25f && p.scale <= 1.6f, l.id + ": distortion keeps the frame filled");
        for (float strength : {1.0f, 2.0f}) {
            s.strength = strength;
            for (auto m : {&Settings::mSwirl, &Settings::mBokeh, &Settings::mSqueeze, &Settings::mGlow, &Settings::mVeil, &Settings::mSoft, &Settings::mCa,
                           &Settings::mDist, &Settings::mVig, &Settings::mColour, &Settings::mBreathe, &Settings::mStreak, &Settings::mGhost}) s.*m = 3;
            s.highlights = 1.5f;
            check(sane(render(l, s, scene, W, H, &depth)), l.id + ": clean with every slider at its end");
            buildParams(l, s, 3840, 2160, true, p);
            check(p.scale > 0.15f && p.scale <= 1.6f, l.id + ": the longest distortion keeps the frame filled");
        }
    }

    // ---- the graphics card gives the same picture
    GpuHost cl;
    if (cl.queue) {
        Workspace ws(cl.backend());
        const size_t n = scene.size() * 4;
        auto a = cl.make(scene.data(), n), b = cl.make(nullptr, n), d = cl.make(depth.data(), n);
        DepthMap dm{d, W, H, W};
        for (size_t i = part; i < db.lenses().size(); i += parts) {
            const Lens& l = db.lenses()[i];
            const int k = int(i);
            Settings s; s.filters[0] = {&fdb.filters()[size_t(k) % fdb.filters().size()], 0.6f};
            if (k % 2) {                                 // a stack, with grads on both sides of a star
                int slot = 1;
                for (const char* id : {"gradsunset", "star6", "gradneutral", "blackmist", "warm85"}) s.filters[slot++] = {&fdb.filters()[size_t(fdb.indexOf(id))], 0.6f};
            }
            s.diopter = k % 3 == 0; s.transfer = k % 10; s.draft = k % 7 == 0; s.rmDist = k % 5 == 0 ? 0.4f : 0; s.view = k % 11 < 5 ? k % 11 : VIEW_RESULT;
            s.closed = float(k % 9); s.best = k % 4 == 1;
            Pic c = render(l, s, scene, W, H, &depth), g(c.size());
            renderLens(ws, l, s, W, H, {a, W}, {b, W}, &dm);
            cl.get(g.data(), b, n);
            float m = maxDiff(c, g);
            check(m < 2e-3f, l.id + ": graphics card matches processor: " + std::to_string(m));
        }
    }
}

// engine_tests LENSES FILTERS [part/parts for some of the lenses, or "rest" for everything else]
int main(int argc, char** argv) {
    // ---- library
    LensDb db;
    std::vector<std::string> err;
    std::stringstream ss;
    if (argc > 1) { std::ifstream f(argv[1]); ss << f.rdbuf(); }
    check(db.parse(ss.str(), &err), "lens library loads");
    for (auto& e : err) check(false, "lens library: " + e);
    {
        size_t described = 0;
        for (auto& l : db.lenses()) described += l.id.find('@') == std::string::npos;
        check(described >= 300, "all lenses present");
        size_t inFamilies = 0;
        for (auto& f : db.families()) {
            inFamilies += f.members.size();
            check(f.members.size() <= 16, f.name + ": a short focal length menu");
            for (size_t i = 1; i < f.members.size(); i++)
                check(db.lenses()[size_t(f.members[i])].mm >= db.lenses()[size_t(f.members[i - 1])].mm, f.name + ": focal lengths in order");
        }
        size_t waiting = 0;
        for (auto& l : db.lenses()) waiting += l.waiting;
        check(inFamilies + waiting == db.lenses().size(), "every lens is in one family, or waits for data");
        for (auto& f : db.families()) for (int i : f.members) check(!db.lenses()[size_t(i)].waiting, db.lenses()[size_t(i)].id + ": not in a menu while it waits");
        int w = db.indexOf("k35@18"), t = db.indexOf("k35@85");
        check(w >= 0 && t >= 0, "sets have their other focal lengths");
        if (w >= 0 && t >= 0) check(db.lenses()[size_t(w)].size < db.lenses()[size_t(t)].size && db.lenses()[size_t(w)].k1 > db.lenses()[size_t(t)].k1, "long lenses blur more and bend less");
        for (auto& f : db.families()) if (f.name == "Canon K35")
            check(db.lenses()[size_t(f.members[size_t(db.nearest(f, 50))])].id == "k35" && db.nearest(f, 10) == 0, "nearest focal length");
        LensDb odd; std::vector<std::string> e;
        odd.parse("@family a swirl=0.5\nx | X | G | a | mm=18,50*,zz\ny | Y | G | a | mm=18,50\nz | Z/fast | G | a |\n", &e);
        check(e.size() == 3 && odd.lenses().size() == 4, "bad focal lengths are reported");
    }
    {   // ---- traced designs and aperture rings
        size_t traced = 0;
        for (auto& l : db.lenses()) {
            check(!l.stops.empty(), l.id + ": has its aperture marks, or none");
            check(l.stops == "none" ? l.marks.empty() : l.marks.size() >= 3 && l.marks.size() <= 14, l.id + ": enough marks");
            for (size_t i = 1; i < l.marks.size(); i++) check(l.marks[i] > l.marks[i - 1] * 1.05f, l.id + ": marks go up");
            // the number in the name is the first mark, unless the name rounds it
            const size_t f = l.name.find("mm f");
            if (f != std::string::npos && !l.marks.empty()) check(std::fabs(std::atof(l.name.c_str() + f + 4) - l.marks[0]) < 0.01, l.id + ": first mark matches the name");
            check(l.closed.size() == 4, l.id + ": knows what closing the iris does");
            for (auto& c : l.closed) check(!c.optics == !l.optics, l.id + ": traced at every stop");
            if (!l.optics) continue;
            traced++;
            check(l.optics->ghosts.size() <= MAX_GHOSTS && !l.optics->ghosts.empty(), l.id + ": reflections");
            for (auto& d : l.optics->disc) {
                float sum = 0;
                for (auto& c : d) sum += c.g;
                check(d.size() == DISC_RINGS && std::fabs(sum / DISC_RINGS - 1) < 0.02f, l.id + ": light across the disc adds up");
            }
        }
        check(traced >= 88, "traced lenses present: " + std::to_string(traced));
        std::set<std::string> ids;
        for (auto& l : db.lenses()) ids.insert(l.id);
        std::istringstream in(kOpticsData);
        for (std::string line; std::getline(in, line);)
            if (!line.empty() && line[0] != '#') check(ids.count(line.substr(0, line.find_first_of(" +"))) == 1, "a lens for every traced design: " + line.substr(0, 30));
        const std::string one = "@family a swirl=0.5 cat=1 vig=1 stops=f2-16\nx | X | G | a |\n";
        std::vector<std::string> e;
        LensDb odd;
        for (const char* bad : {"x vig=abc", "x vig=1", "x vig=1 back=1,1 front=1,1", "x nonsense"}) {
            e.clear();
            check(odd.parse(one, &e, bad) && !e.empty() && !odd.lenses()[0].optics && odd.lenses()[0].vig == 1, std::string("bad optics are refused: ") + bad);
        }
        e.clear();
        check(odd.parse(one, &e, "") && e.empty(), "no optics at all is fine");
        const Lens& l = odd.lenses()[0];
        check(l.marks == std::vector<float>({2, 2.8f, 4, 5.6f, 8, 11, 16}) && !l.tstops, "a range of marks");
        check(closeIris(l, 0).vig == 1 && closeIris(l, 2).size == 0.5f && closeIris(l, 2).cat == 2 * l.cat && closeIris(l, 2).catr == 2 * l.catr && closeIris(l, 7).size < 0.1f, "closing the iris");
        for (const char* bad : {"2-16", "f", "f4-2", "f2,1.4", "f2/2.8-16", "fx-16"}) {
            e.clear();
            odd.parse(std::string("@family a\nx | X | G | a | stops=") + bad, &e);
            check(e.size() == 1, std::string("bad marks are reported: ") + bad);
        }
        odd.parse("@family a\nx | X | G | a | mm=18,50* stops=T2.8/1.4-22\n", nullptr);
        for (auto& o : odd.lenses()) check(o.tstops && o.marks[0] == (o.mm == 18 ? 2.8f : 1.4f), "each focal length has its own first mark");
    }
    {   // colour of the glass and its coatings
        Lens l;
        Rgb c = glassColour(l, false);
        check(c.r == 1 && c.g == 1 && c.b == 1, "bare new glass has no colour");
        l.coats = 10;
        c = glassColour(l, false);
        const Rgb side = glassColour(l, true);
        check(c.g > c.r && c.r > c.b, "single coatings let green through best");
        check(side.r < c.r && side.b > c.b, "and the corners are cooler");
        l.yellow = 0.3f;
        const Rgb old = glassColour(l, false);
        check(old.b < 0.8f * c.b && std::fabs(old.r - old.g) < 0.05f, "old glass is yellow, not orange");
        // documented flare colours win over the traced average, whatever the coating guess
        const Lens& zeiss = db.lenses()[size_t(db.indexOf("superspeed1"))];
        float r = 0, b = 0;
        for (auto& g : zeiss.optics->ghosts) { r += g.light.r * g.radius; b += g.light.b * g.radius; }
        check(b > 1.5f * r, "Super Speed flares are blue");
    }
    {   // every lens has its own colour and contrast, and the contrast comes back when it closes
        std::map<std::array<float, 11>, std::string> seen;
        for (auto& l : db.lenses()) {
            for (auto& c : l.closed) check(l.contrast > 0 ? c.contrast == l.contrast : std::fabs(c.contrast) <= std::fabs(l.contrast) * 0.5f, l.id + " gets its contrast back when it closes");
            if (l.waiting || l.id.find('@') != std::string::npos) continue;
            const Rgb c = glassColour(l, false), e = glassColour(l, true);
            const auto same = seen.emplace(std::array<float, 11>{c.r, c.g, c.b, e.r, e.g, e.b, l.contrast, l.veil, l.vcol.r, l.vcol.g, l.vcol.b}, l.id);
            check(same.second, l.id + " has the same colour and contrast as " + same.first->second);
        }
    }
    LensDb shipped;
    err.clear();
    check(shipped.parse(kLensData, &err) && err.empty(), "shipped library loads");
    check(shipped.lenses().size() == db.lenses().size(), "shipped library is complete");
    for (size_t i = 0; i < db.lenses().size() && i < shipped.lenses().size(); i++) {
        const Lens &a = db.lenses()[i], &b = shipped.lenses()[i];
        check(a.id == b.id && a.swirl == b.swirl && a.scol.r == b.scol.r && a.vig == b.vig, "stripping keeps traits: " + a.id);
        for (size_t j = 0; j < i; j++) check(db.lenses()[j].name != a.name, "unique name: " + a.name);
    }
    {
        LensDb bad;
        err.clear();
        check(!bad.parse("nonsense\n@family a swirl=abc\nx | X | G | missing |\n", &err), "a broken library is refused");
        check(err.size() == 3, "each broken line is reported");
        check(bad.parse("@family a swirl=0.5\r\nx | X | G | a | glow=0.1\r\nx | Y | G | a |\r\n", &err) && bad.lenses().size() == 1, "duplicates and CRLF");
        if (std::setlocale(LC_ALL, "de_DE.UTF-8") || std::setlocale(LC_ALL, "C")) {
            LensDb de; de.parse("@family a swirl=0.5\nx | X | G | a |");
            check(de.lenses()[0].swirl == 0.5f, "numbers do not depend on the system language");
            std::setlocale(LC_ALL, "C");
        }
    }

    FilterDb fdb, fshipped;
    err.clear();
    if (argc > 2) { std::ifstream f(argv[2]); std::stringstream fs; fs << f.rdbuf(); fdb.parse(fs.str(), &err); }
    for (auto& e : err) check(false, "filter library: " + e);
    check(fdb.filters().size() >= 30, "all filters present");
    check(fshipped.parse(kFilterData) && fshipped.filters().size() == fdb.filters().size(), "shipped filters are complete");
    for (const char* brand : {"Tiffen", "Schneider"}) check(std::string(kFilterData).find(brand) == std::string::npos, "no brand name ships with the filters");

    const std::string only = argc > 3 ? argv[3] : "";
    unsigned part = 0, parts = 1;
    if (only.find('/') != std::string::npos) {
        check(std::sscanf(only.c_str(), "%u/%u", &part, &parts) == 2 && part < parts, "which lenses to test");
        if (part < parts) everyLens(db, fdb, part, parts);
        return report();
    }
    if (only != "rest") everyLens(db, fdb, 0, 1);

    const int W = 176, H = 100;
    Pic scene, depth;
    makeScene(scene, depth, W, H, W);

    // ---- nothing in, nothing changed
    for (int t = 0; t < 10; t++) {
        Settings s;
        s.transfer = t;
        s.skin = 0;
        float d = maxDiff(render(plain(), s, scene, W, H, &depth), scene);
        s.blur = 0;
        d = maxDiff(render(plain(), s, scene, W, H, &depth), scene);
        check(d < 2e-4f, "a perfect lens changes nothing, encoding " + std::to_string(t) + ": " + std::to_string(d));
        // values across the whole range, including below black and above white
        Pic ramp(size_t(W) * H * 4);
        for (size_t i = 0; i < ramp.size() / 4; i++) {
            float v = -0.05f + 1.15f * float(i) / (W * H);
            ramp[i * 4] = v; ramp[i * 4 + 1] = v * 0.9f; ramp[i * 4 + 2] = v * 0.7f; ramp[i * 4 + 3] = 0.5f;
        }
        d = maxDiff(render(plain(), s, ramp, W, H), ramp);
        check(d < 1.5e-3f, "encoding round trip " + std::to_string(t) + ": " + std::to_string(d));
    }
    const Lens& hel = db.lenses()[size_t(std::max(0, db.indexOf("helios44")))];
    {
        Settings s; s.strength = 0;
        check(maxDiff(render(hel, s, scene, W, H, &depth), scene) == 0, "strength 0 is bit-exact");
        s.rmDist = 0.3f;
        check(maxDiff(render(hel, s, scene, W, H, &depth), scene) > 0.01f, "lens removal still works at strength 0");
    }

    // ---- the iris
    {
        const Lens& fast = db.lenses()[size_t(std::max(0, db.indexOf("takumar50")))];
        const int w = 480, h = 270;
        Pic grey(size_t(w) * h * 4, 0.3f), big, away;
        Settings s; s.blur = 0; s.transfer = 0; s.mDist = 0; s.mColour = 0; s.mVeil = 0;
        auto corner = [&](float stops) { s.closed = stops; return render(fast, s, grey, w, h)[(size_t(4) * w + 4) * 4 + 1]; };
        const float open = corner(0), two = corner(2), five = corner(5);
        check(two > open * 1.1f && five >= two * 0.99f, "corners brighten: " + std::to_string(open) + " " + std::to_string(two) + " " + std::to_string(five));
        makeScene(big, away, w, h, w);
        Settings b; b.mDist = b.mBreathe = 0;
        auto detail = [&](float stops) {
            b.closed = stops;
            Pic o = render(fast, b, big, w, h, &away);
            double d = 0;
            for (size_t i = 4; i < o.size(); i++) d += std::fabs(o[i] - o[i - 4]);
            return d;
        };
        const double d0 = detail(0), d2 = detail(2), d7 = detail(7);
        check(d2 > d0 * 1.02 && d7 > d2 * 1.02, "the background gets sharper stop by stop");
        b.closed = 0; b.best = true;
        Pic best = render(fast, b, big, w, h, &away);
        b.best = false;
        check(sane(best) && maxDiff(best, render(fast, b, big, w, h, &away)) < 0.35f, "best quality is the same picture");
        std::vector<Ray> rays;
        Params p;
        Settings r;
        buildParams(fast, r, w, h, false, p, &rays);
        check(rays.empty(), "no star wide open");
        r.closed = 7;
        buildParams(fast, r, w, h, false, p, &rays);
        check(rays.size() == size_t(fast.blades % 2 ? fast.blades : fast.blades / 2), "a star with the right number of points at f/16");
    }

    // ---- Fine Tune: a control is on the panel exactly when the lens has something for it
    for (auto& l : db.lenses())
        for (float closed : {0.0f, 7.0f}) {
            const Traits t = traitsOf(l, closed, true), off = traitsOf(l, closed, false);
            check(!off.swirl && !off.bokeh && !off.oval, l.id + ": nothing to say about blur without blur");
            struct { const char* name; bool used; float Settings::*m; } all[] = {
                {"swirl", t.swirl, &Settings::mSwirl}, {"bokeh", t.bokeh, &Settings::mBokeh}, {"oval", t.oval, &Settings::mSqueeze}, {"glow", t.glow, &Settings::mGlow},
                {"haze", t.veil, &Settings::mVeil}, {"streaks", t.streak, &Settings::mStreak}, {"ghosts", t.ghost, &Settings::mGhost}, {"soft", t.soft, &Settings::mSoft},
                {"fringing", t.ca, &Settings::mCa}, {"distortion", t.dist, &Settings::mDist}, {"vignette", t.vig, &Settings::mVig}, {"colour", t.colour, &Settings::mColour},
                {"breathing", t.breathe, &Settings::mBreathe}};
            Params a, b;
            std::vector<Ray> ra, rb;
            Settings s;
            s.closed = closed; s.blur = 1;
            buildParams(l, s, 1920, 1080, true, a, &ra);
            for (auto& c : all) {
                s.*c.m = 0;
                buildParams(l, s, 1920, 1080, true, b, &rb);
                s.*c.m = 1;
                const bool acts = std::memcmp(&a, &b, sizeof a) != 0 || ra.size() != rb.size();
                check(c.used || !acts, l.id + ": hides a working control: " + c.name);
                check(!c.used || acts || !std::strcmp(c.name, "bokeh"), l.id + ": shows a dead control: " + c.name);
                // past 200 every slider goes on, well beyond what 200 gives
                if (!c.used || closed > 0) continue;
                auto looks = [&](float m) {
                    Settings q = s;
                    q.*c.m = m;
                    q.focus = 1;
                    Params p;
                    std::vector<Ray> r;
                    buildParams(l, q, 1920, 1080, true, p, &r);
                    std::vector<float> v(sizeof p / sizeof(float));
                    std::memcpy(v.data(), &p, sizeof p);
                    for (auto& one : r) v.push_back(one.gain);
                    return v;
                };
                const auto at0 = looks(1), at2 = looks(2), mid = looks(2.001f), at3 = looks(3);
                float jump = 0, more = 0;
                for (size_t i = 0; i < std::min(at2.size(), at3.size()); i++) {
                    if (!std::isfinite(at2[i]) || !std::isfinite(at3[i]) || std::fabs(at0[i]) > 1e5f || std::fabs(at3[i]) > 1e5f) continue;
                    jump = std::max(jump, std::fabs(mid[i] - at2[i]) / (0.5f + std::fabs(at2[i])));
                    more = std::max(more, std::fabs(at3[i] - at2[i]) / (0.05f + std::fabs(at2[i])));
                }
                check(jump < 0.05f, l.id + ": no jump at 200: " + c.name + " " + std::to_string(jump));
                check(more > 0.03f, l.id + ": 300 goes further than 200: " + c.name + " " + std::to_string(more));
            }
        }

    // ---- filters
    {   // together they do what glass in front of a lens does
        auto of = [&](const char* id) { return &fdb.filters()[size_t(fdb.indexOf(id))]; };
        auto with = [&](std::vector<const char*> ids, int view = VIEW_RESULT) {
            Settings s; s.strength = 0; s.view = view; s.flareThreshold = 0.3f; s.gradSoft = 0.2f; s.gradPos = 0.5f;
            for (size_t i = 0; i < ids.size(); i++) s.filters[i] = {of(ids[i]), 1};
            return render(plain(), s, scene, W, H, &depth);
        };
        const std::pair<const char*, const char*> pairs[] = {{"blackmist", "warm85"}, {"star4", "cool80"}, {"star6", "blackmist"}, {"fog", "lowcon"}, {"gradblue", "gradneutral"},
                                                             {"streakblue", "tobacco"}, {"gradneutral", "whitemist"}, {"star4", "streakgold"}};
        for (auto& p : pairs) check(maxDiff(with({p.first, p.second}), with({p.second, p.first})) < 2e-3f, std::string("order makes no difference: ") + p.first + ", " + p.second);
        check(maxDiff(with({"star4", "gradneutral"}), with({"gradneutral", "star4"})) > 0.02f, "it does for a star and a grad");
        // the front grad darkens the lamp, so its lines are weaker everywhere; one behind the star darkens the lines where they are
        auto sum = [&](const Pic& p, int c, int from, int to) { double m = 0; for (int y = from; y < to; y++) for (int x = 0; x < W; x++) m += p[(size_t(y) * W + x) * 4 + size_t(c)]; return m; };
        const Pic lines = with({"star4"}, VIEW_FLARES), warm = with({"star4", "warm85"}, VIEW_FLARES), sepia = with({"star4", "sepia"}, VIEW_FLARES), mist = with({"star4", "blackmist"}, VIEW_FLARES);
        check(sum(lines, 0, 0, H) > 1, "the star has lines");
        check(sum(warm, 0, 0, H) / sum(warm, 2, 0, H) > 1.2 * sum(lines, 0, 0, H) / sum(lines, 2, 0, H), "a colour filter colours the star");
        check(sum(sepia, 0, 0, H) / sum(sepia, 2, 0, H) > 1.1 * sum(lines, 0, 0, H) / sum(lines, 2, 0, H), "and so does sepia");
        check(sum(mist, 1, 0, H) < 0.95 * sum(lines, 1, 0, H), "mist takes light from the star");
        const Pic behind = with({"star4", "gradneutral"}, VIEW_FLARES);
        const int up = H * 3 / 4, down = H / 4;          // the first row is the bottom one, and the grad darkens the top
        const double top = sum(behind, 1, up, H) / sum(lines, 1, up, H), bottom = sum(behind, 1, 0, down) / sum(lines, 1, 0, down);
        check(top < 0.75 && bottom > 0.98, "a grad behind the star darkens its lines on the dark side only: " + std::to_string(top) + " " + std::to_string(bottom));
        // what is left over multiplies
        Params a, b, ab;
        auto params = [&](std::vector<const char*> ids, Params& p) {
            Settings s; s.strength = 0;
            for (size_t i = 0; i < ids.size(); i++) s.filters[i] = {of(ids[i]), 1};
            buildParams(plain(), s, W, H, true, p);
        };
        auto close = [](float x, float y) { return std::fabs(x - y) < 1e-4f; };
        params({"whitemist"}, a); params({"fog"}, b); params({"whitemist", "fog"}, ab);
        check(close(ab.core, a.core * b.core) && close(1 - ab.veil, (1 - a.veil) * (1 - b.veil)) && close(1 + ab.contrast, (1 + a.contrast) * (1 + b.contrast)), "diffusion filters multiply");
        params({"warm81"}, a); params({"cool80"}, b); params({"warm81", "cool80"}, ab);
        check(close(ab.fR, a.fR * b.fR) && close(ab.fB, a.fB * b.fB), "colours multiply");
        params({"gradneutral"}, a); params({"gradblue"}, b); params({"gradneutral", "gradblue"}, ab);
        check(close(ab.grR, a.grR * b.grR) && close(ab.grB, a.grB * b.grB), "grads multiply");
        std::vector<Ray> r1, r2;
        Params q;
        Settings s; s.strength = 0;
        for (const char* id : {"star4", "netblack"}) {
            s.filters[0] = {of(id), 0.6f};
            buildParams(plain(), s, W, H, true, q, &r1);
            check(close(r1[0].gain, of(id)->gain * std::sqrt(0.6f)), std::string("alone, nothing is taken away: ") + id);
        }
    }
    for (auto& f : fdb.filters()) {
        Settings s; s.strength = 0;
        s.filters[0] = {&f, 1};
        check(!isUntouched(s), f.id + ": works with the lens off");
        Pic one = render(hel, s, scene, W, H, &depth);
        check(sane(one), f.id + ": clean picture");
        double d1 = 0, d0 = 0;
        for (size_t i = 0; i < one.size(); i++) d1 += std::fabs(one[i] - scene[i]);
        check(d1 / one.size() > 3e-4, f.id + ": has a visible effect: " + std::to_string(d1 / one.size()));
        s.filters[0].strength = 0.18f;
        Pic low = render(hel, s, scene, W, H, &depth);
        for (size_t i = 0; i < one.size(); i++) d0 += std::fabs(low[i] - scene[i]);
        check(d0 < d1, f.id + ": 1/8 is weaker than 1");
        s.strength = 2; s.filters[0].strength = 1.7f; s.filters[1] = {&f, 1.7f};
        check(sane(render(db.lenses()[size_t(db.indexOf("toddao"))], s, scene, W, H, &depth)), f.id + ": clean when stacked and pushed");
    }
    {   // ordinary graded footage: lights at 90%, nothing clipped, filters as they come
        const int w = 960, h = 540;
        Pic night(size_t(w) * h * 4, 1.0f);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++) {
            const bool lamp = std::hypot(x % 240 - 120.0f, y % 270 - 135.0f) < 5;
            night[(size_t(y) * w + x) * 4 + c] = lamp ? 0.9f : 0.25f;
        }
        auto strongest = [&](const Settings& s) {        // on the thousandth of the picture that changes most
            Pic o = render(hel, s, night, w, h);
            std::vector<float> d(o.size());
            for (size_t i = 0; i < o.size(); i++) d[i] = std::fabs(o[i] - night[i]);
            std::nth_element(d.begin(), d.end() - long(d.size() / 1000), d.end());
            return d[d.size() - d.size() / 1000];
        };
        for (auto& f : fdb.filters()) {
            Settings s; s.strength = 0; s.filters[kFilterSlots - 1] = {&f, 0.6f};
            check(strongest(s) > 0.015f, f.id + ": shows on ordinary footage, in the last slot: " + std::to_string(strongest(s)));
        }
        // the threshold decides what counts as a light
        const Filter* star = nullptr;
        for (auto& f : fdb.filters()) if (!star && f.lines > 0) star = &f;
        Settings s; s.strength = 0; s.filters[0] = {star, 1};
        s.flareThreshold = 1;
        const float strict = strongest(s);
        s.flareThreshold = 0;
        check(strongest(s) > 1.2f * strict, "a lower light threshold gives more stars: " + std::to_string(strict) + " " + std::to_string(strongest(s)));
    }
    {   // the quick way of making large blurs looks like the slow one; drafts keep the size and the look
        Pic a, da, b, db2;
        makeScene(a, da, 1276, 718, 1276); makeScene(b, db2, 1280, 720, 1280);
        Settings s;
        auto mean = [](const Pic& p) { double m = 0; for (float v : p) m += v; return m / p.size(); };
        check(std::fabs(mean(render(hel, s, a, 1276, 718, &da)) - mean(render(hel, s, b, 1280, 720, &db2))) < 2e-3, "half-size blurs match");
        makeScene(a, da, 2200, 300, 2200);
        Pic full = render(hel, s, a, 2200, 300, &da);
        s.draft = true;
        Pic quick = render(hel, s, a, 2200, 300, &da);
        double d = 0;
        for (size_t i = 0; i < full.size(); i++) d += std::fabs(full[i] - quick[i]);
        check(sane(quick) && d / full.size() < 0.012, "a draft of a large frame looks alike: " + std::to_string(d / full.size()));
    }
    {   // diffusion moves light around, it does not create it
        Settings s; s.strength = 0; s.transfer = 0; s.highlights = 0; s.skin = 0;
        Filter f = fdb.filters()[size_t(fdb.indexOf("classicsoft"))];
        s.filters[0] = {&f, 1};
        Pic flat(size_t(W) * H * 4, 0.4f);
        check(maxDiff(render(plain(), s, flat, W, H), flat) < 2e-3f, "diffusion keeps a flat wall flat");
        // the seam of a split diopter: near side sharp up close, far side sharp in the distance
        Settings d; d.skin = 0; d.focus = 0.75f; d.diopter = true; d.diopterFocus = 0.1f; d.blur = 0.6f; d.edgeClean = 0;
        Pic o = render(plain(), d, scene, W, H, &depth);
        double l = 0, r = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < 44; x++) {
            size_t a = (size_t(y) * W + x) * 4, b = (size_t(y) * W + W - 1 - x) * 4;
            l += std::fabs(o[a] - scene[a]); r += std::fabs(o[b] - scene[b]);
        }
        check(r < 0.2 * l, "split diopter: the far side is sharp on one half only");
    }

    // ---- strength near zero approaches the original
    {
        Settings s; s.strength = 0.002f; s.skin = 0;
        float d = 0; Pic o = render(hel, s, scene, W, H, &depth);
        for (size_t i = 0; i < o.size(); i++) d += std::fabs(o[i] - scene[i]);
        check(d / o.size() < 3e-3f, "strength fades in smoothly from 0: " + std::to_string(d / o.size()));
    }

    // ---- blur
    {   // night lamps far behind the focus
        const int w = 960, h = 540;
        const Pic behind(size_t(w) * h * 4, 0.0f);
        struct At { int x, y; };
        auto night = [&](const std::vector<At>& lamps, float v = 0.9f) {
            Pic p(size_t(w) * h * 4, 0.01f);
            for (auto& l : lamps) for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++)
                for (int c = 0; c < 3; c++) p[(size_t(l.y + j) * w + l.x + i) * 4 + c] = v;
            return p;
        };
        auto shoot = [&](const char* id, const Settings& s, const Pic& in) { return render(db.lenses()[size_t(db.indexOf(id))], s, in, w, h, &behind); };
        Settings disc;
        disc.transfer = 1; disc.highlights = 1; disc.blur = 1; disc.focus = 0.9f; disc.best = true;
        disc.mGhost = disc.mStreak = disc.mGlow = disc.mVeil = disc.mCa = 0;
        // width, height and lean of the disc round a point
        auto measure = [&](const Pic& o, At a) {
            double m = 0, mx = 0, my = 0, xx = 0, yy = 0, xy = 0;
            for (int y = std::max(0, a.y - 80); y < std::min(h, a.y + 80); y++)
                for (int x = std::max(0, a.x - 80); x < std::min(w, a.x + 80); x++) {
                    const double v = o[(size_t(y) * w + x) * 4 + 1] > 0.1f;
                    m += v; mx += v * x; my += v * y; xx += v * x * x; yy += v * y * y; xy += v * x * y;
                }
            m = std::max(m, 1.0); mx /= m; my /= m;
            struct Shape { double w, h, lean, x, y; } r{std::sqrt(xx / m - mx * mx), std::sqrt(yy / m - my * my), 0, mx + 0.5, my + 0.5};
            r.lean = (xy / m - mx * my) / (r.w * r.h);
            return r;
        };
        const At mid{w / 2, h / 2}, side{w - 90, h / 2};
        for (const char* id : {"cseries", "hawk74", "kowaana", "lomosquare"}) {
            const Pic o = shoot(id, disc, night({mid, side}));
            const auto a = measure(o, mid), b = measure(o, side);
            check(std::fabs(a.h / a.w - 2) < 0.35, std::string(id) + ": ovals twice as tall as wide, " + std::to_string(a.h / a.w));
            check(std::fabs(b.lean) < 0.1 && b.h > b.w, std::string(id) + ": and upright at the side");
        }
        // how far the rim is from a circle
        auto corners = [&](float closed) {
            Settings s = disc; s.closed = closed;
            const Pic o = shoot("pentacon", s, night({mid}));
            const auto c = measure(o, mid);
            double least = 1e9, most = 0;
            for (int k = 0; k < 72; k++) {
                double r = 0;
                while (r < 90 && o[(size_t(c.y + r * std::sin(k * 0.0873)) * w + size_t(c.x + r * std::cos(k * 0.0873))) * 4 + 1] > 0.1f) r += 0.25;
                least = std::min(least, r); most = std::max(most, r);
            }
            return most / std::max(least, 1.0);
        };
        const double open = corners(0), shut = corners(2);
        check(open < 1.06, "wide open the disc is round: " + std::to_string(open));
        check(shut > open + 0.04, "stopped down the blades show: " + std::to_string(shut));
        // streaks are for the light that outshines the rest
        auto flare = [&](const Pic& in) {
            Settings s; s.transfer = 1; s.blur = 0; s.view = VIEW_FLARES;
            double sum = 0;
            const Pic o = shoot("cseries", s, in);
            for (size_t i = 0; i < o.size(); i++) if (i % 4 < 3) sum += o[i];
            return sum;
        };
        std::vector<At> many;
        for (int j = 0; j < 6; j++) for (int i = 0; i < 12; i++) many.push_back({40 + 80 * i, 45 + 90 * j});
        const double one = flare(night({mid})), all = flare(night(many));
        check(one > 1 && all < one * double(many.size()) * 0.35, "a crowd of small lights does not fill the picture with streaks: " + std::to_string(one) + " " + std::to_string(all));
        // and for real lamps only
        auto disc2 = [&](Pic& p, float x, float y, float r, float v) {
            for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
                const float k = std::min(std::max(r - std::hypot(i + 0.5f - x, j + 0.5f - y) + 0.5f, 0.0f), 1.0f);
                for (int c = 0; c < 3; c++) p[(size_t(j) * w + i) * 4 + c] += k * (v - p[(size_t(j) * w + i) * 4 + c]);
            }
        };
        auto box = [&](Pic& p, int x, int y, int bw, int bh, float v) {
            for (int j = std::max(y, 0); j < std::min(y + bh, h); j++) for (int i = std::max(x, 0); i < std::min(x + bw, w); i++)
                for (int c = 0; c < 3; c++) p[(size_t(j) * w + i) * 4 + c] = v;
        };
        const Pic dark(size_t(w) * h * 4, 0.1f);
        for (const char* id : {"cseries", "cineovision", "autopanatar", "kowaana"}) {
            auto shine = [&](const Pic& in) {
                Settings s; s.transfer = 1; s.blur = 0; s.view = VIEW_FLARES;
                double sum = 0;
                const Pic o = shoot(id, s, in);
                for (size_t i = 0; i < o.size(); i++) if (i % 4 < 3) sum += std::pow(std::max(o[i], 0.0f), 2.4f);
                return sum;
            };
            Pic lamp = dark, words = dark, paper = dark, wall = dark, dull = dark, screen = dark;
            disc2(lamp, 220, 150, 12, 1);
            for (int line = 0; line < 3; line++) for (int k = 0; k < 16; k++) {      // strokes, bars and dots in rows, as letters are
                const int x = 140 + k * 42, y = 150 + line * 90;
                box(words, x, y, 9, 50, 1);
                if (k % 3) box(words, x, y + (k % 2) * 20, 30, 9, 1);
                if (k % 4 == 1) disc2(words, float(x + 34), float(y + 45), 5, 1);
            }
            box(paper, 300, 150, 200, 260, 1);
            box(wall, 0, 0, w, 210, 1);
            box(screen, 520, 120, 330, 190, 1); disc2(screen, 220, 150, 12, 1);
            disc2(dull, 220, 150, 12, 0.8f);
            const double all = shine(lamp);
            const std::string n = id;
            check(all > 20, n + ": a lamp flares: " + std::to_string(all));
            check(shine(words) < 0.03 * all, n + ": writing does not: " + std::to_string(shine(words)));
            check(shine(paper) < 0.03 * all, n + ": nor does a sheet of paper: " + std::to_string(shine(paper)));
            check(shine(wall) < 0.03 * all, n + ": nor a bright sky: " + std::to_string(shine(wall)));
            check(shine(dull) < 0.03 * all, n + ": nor something pale: " + std::to_string(shine(dull)));
            check(shine(screen) > 0.4 * all && shine(screen) < 1.6 * all, n + ": a lamp beside a screen still does, alone: " + std::to_string(shine(screen)));
            double least = 1e9, most = 0;
            for (int i = 0; i < 6; i++) {
                Pic on = dark;
                disc2(on, 220 + 0.37f * i, 150 + 0.23f * i, 4, 1);
                const double f = shine(on);
                least = std::min(least, f); most = std::max(most, f);
            }
            check(least > 0.6 * most, n + ": the flare of a small lamp does not flicker as it moves: " + std::to_string(least) + " " + std::to_string(most));
        }
        // lights the user places
        for (const char* id : {"cseries", "cineovision"}) {
            const std::string n = id;
            auto shoot2 = [&](const Pic& in, int mode, std::vector<Light> lights, float hue = 0, int transfer = 1) {
                Settings s; s.transfer = transfer; s.blur = 0; s.view = VIEW_FLARES; s.flareMode = mode; s.flareHue = hue;
                s.lightCount = int(lights.size());
                std::copy(lights.begin(), lights.end(), s.lights);
                return shoot(id, s, in);
            };
            auto sum = [&](const Pic& o, int c = -1) {
                double t = 0;
                for (size_t i = 0; i < o.size(); i++) if (i % 4 < 3 && (c < 0 || int(i % 4) == c)) t += std::pow(std::max(o[i], 0.0f), 2.4f);
                return t;
            };
            Pic lamp = dark, pale = dark;
            disc2(lamp, 220, 150, 12, 1); disc2(pale, 220, 150, 12, 0.8f);
            Light on; on.x = 220.0f / w; on.y = 150.0f / h;
            Light own = on; own.kind = LIGHT_ALWAYS; own.size = 0.06f;
            Light off = on; off.x = 0.7f; off.y = 0.7f;
            const double all = sum(shoot2(lamp, FLARES_AUTO, {on}));
            check(sum(shoot2(lamp, FLARES_MANUAL, {})) == 0, n + ": manual without lights draws nothing");
            check(sum(shoot2(lamp, FLARES_MANUAL, {off})) < 0.01 * all, n + ": nor does a circle around nothing bright");
            const double picked = sum(shoot2(lamp, FLARES_MANUAL, {on}));
            check(picked > 0.5 * all && picked < 2.5 * all, n + ": a picked lamp flares as it does by itself: " + std::to_string(all) + " " + std::to_string(picked));
            check(sum(shoot2(pale, FLARES_MANUAL, {on})) > 0.1 * all, n + ": also one that does not flare by itself");
            const double alone = sum(shoot2(dark, FLARES_MANUAL, {own}));
            check(alone > 0.4 * all, n + ": one that is always on needs no light in the picture: " + std::to_string(alone));
            own.gain = 0; check(sum(shoot2(dark, FLARES_MANUAL, {own})) == 0, n + ": no brightness, no flare"); own.gain = 1;
            own.ghost = 0; const double lines = sum(shoot2(dark, FLARES_MANUAL, {own}));
            own.ghost = 1; own.streak = 0; const double spots = sum(shoot2(dark, FLARES_MANUAL, {own}));
            own.streak = 1;
            check(lines > 0 && spots > 0 && lines < alone && spots < alone, n + ": lines and reflections of a light apart: " + std::to_string(lines) + " " + std::to_string(spots));
            own.warm = 1; const Pic warm = shoot2(dark, FLARES_MANUAL, {own});
            own.warm = -1; const Pic cold = shoot2(dark, FLARES_MANUAL, {own}); own.warm = 0;
            check(sum(warm, 0) / sum(warm, 2) > 1.2 * sum(cold, 0) / sum(cold, 2), n + ": warmth");
            const Pic plainHue = shoot2(dark, FLARES_MANUAL, {own}), other = shoot2(dark, FLARES_MANUAL, {own}, 120);
            check(sum(other, 2) / sum(other) < 0.8 * sum(plainHue, 2) / sum(plainHue), n + ": the color shift takes the blue away");
            check(sum(shoot2(lamp, FLARES_BOTH, {off})) > 0.9 * all, n + ": both keeps the ones found");
            Light loose = on; loose.x += 0.05f; loose.y += 0.06f; loose.reach = 0.16f;
            const double led = sum(shoot2(lamp, FLARES_MANUAL, {loose}));
            check(led > 0.4 * all && led < 3 * all, n + ": a crosshair near a lamp locks on: " + std::to_string(all) + " " + std::to_string(led));
            Pic half = lamp, gone = lamp;
            box(half, 220, 0, 200, h, 0.1f); box(gone, 180, 0, 200, h, 0.1f);
            const double some = sum(shoot2(half, FLARES_MANUAL, {loose}));
            check(some > 0.1 * led && some < 0.85 * led, n + ": half covered it flares less: " + std::to_string(some));
            check(sum(shoot2(gone, FLARES_MANUAL, {loose})) < 0.01 * all, n + ": and not at all when it is covered");
            box(gone, 180, 0, 200, h, 0.85f);
            check(sum(shoot2(gone, FLARES_MANUAL, {loose})) < 0.01 * all, n + ": also not by a white shirt");
            Light second = own; second.x = 0.75f; second.y = 0.7f;
            check(sum(shoot2(lamp, FLARES_BOTH, {second})) > 1.3 * all, n + ": and adds the placed ones");
            check(sane(shoot2(lamp, FLARES_BOTH, std::vector<Light>(kLights, own), 0, 0)), n + ": eight at once");
        }
        {   // every lens with photos of its flares draws its own
            std::map<const Flares*, std::string> own;
            for (auto& l : db.lenses()) if (l.flares && !own.count(l.flares.get())) own[l.flares.get()] = l.id;
            check(own.size() >= 17, "flares measured in photos: " + std::to_string(own.size()));
            Pic lamp = dark;
            disc2(lamp, 220, 150, 12, 1);
            std::vector<Pic> seen;
            for (const char* id : {"kowaana", "lomoround", "autopanatar", "toddao", "cineovision", "iscopre36", "isco42"}) {
                Settings s; s.transfer = 1; s.blur = 0; s.view = VIEW_FLARES;
                seen.push_back(shoot(id, s, lamp));
            }
            for (size_t a = 0; a < seen.size(); a++) for (size_t b = 0; b < a; b++)
                check(apart(seen[a], seen[b], 0.05f) > size_t(w) * h / 100, "two anamorphic lenses flare differently: " + std::to_string(a) + " " + std::to_string(b));
        }
        // a star or streak filter works on every light, also on those of flat footage, far below white
        for (float peak : {1.0f, 0.66f}) for (const char* id : {"star4", "star6", "star8", "streakblue", "streakgold", "streakclear"}) {
            Pic flat(size_t(w) * h * 4, 1);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++)
                flat[(size_t(y) * w + x) * 4 + c] = std::hypot(x - w / 2, y - h / 2) < 9 ? peak : 0.25f;
            Settings s; s.strength = 0; s.blur = 0;
            const Pic plain = shoot("helios44", s, flat);
            s.filters[0] = {&fdb.filters()[size_t(fdb.indexOf(id))], 0.6f};
            const Pic o = shoot("helios44", s, flat);
            int seen = 0;
            for (size_t i = 0; i < o.size(); i += 4) seen += std::max({o[i] - plain[i], o[i + 1] - plain[i + 1], o[i + 2] - plain[i + 2]}) > 0.03f;
            check(seen > 500, std::string(id) + " shows on a light of " + std::to_string(peak) + ": " + std::to_string(seen));
            // but not on an even wall
            Pic wall(flat.size(), peak);
            check(maxDiff(shoot("helios44", s, wall), shoot("helios44", [&] { Settings t = s; t.starLength = 0.01f; return t; }(), wall)) < 0.02f, std::string(id) + " leaves a plain wall alone");
        }
        // and about as strongly at every size, so that a proxy looks like the final picture
        for (const char* id : {"star4", "streakblue"}) {
            double least = 1e9, most = 0;
            for (int big : {640, 800, 960, 1280, 1600, 1920}) {
                const int tall = big * 9 / 16;
                Pic flat(size_t(big) * tall * 4, 1);
                for (int y = 0; y < tall; y++) for (int x = 0; x < big; x++) for (int c = 0; c < 3; c++)
                    flat[(size_t(y) * big + x) * 4 + c] = std::hypot(x - big / 2, y - tall / 2) < 0.0095 * big ? 0.68f : 0.42f;
                Settings s; s.strength = 0; s.blur = 0;
                const Pic plain = render(hel, s, flat, big, tall);
                s.filters[0] = {&fdb.filters()[size_t(fdb.indexOf(id))], 0.6f};
                const Pic o = render(hel, s, flat, big, tall);
                double sum = 0;
                for (size_t i = 0; i < o.size(); i++) sum += o[i] - plain[i];
                sum /= double(o.size());
                least = std::min(least, sum); most = std::max(most, sum);
            }
            check(least > 0 && most < 1.7 * least, std::string(id) + ": as strong at every size, " + std::to_string(least) + " to " + std::to_string(most));
        }
        // every filter still counts in a full stack
        {
            Pic picture(size_t(w) * h * 4, 1);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++)
                picture[(size_t(y) * w + x) * 4 + c] = std::hypot(x % 240 - 120, y % 270 - 135) < 7 ? 0.9f - 0.1f * c : 0.2f + 0.4f * y / h;
            const char* stack[kFilterSlots] = {"gradsunset", "star4", "blackmist", "warm85", "streakblue", "netblack", "gradblue", "fog", "cool82", "star6"};
            Settings all; all.strength = 0; all.blur = 0;
            for (int k = 0; k < kFilterSlots; k++) all.filters[k] = {&fdb.filters()[size_t(fdb.indexOf(stack[k]))], 0.6f};
            const Pic whole = shoot("helios44", all, picture);
            check(sane(whole), "ten filters: a clean picture");
            for (int k = 0; k < kFilterSlots; k++) {
                Settings less = all; less.filters[k].filter = nullptr;
                const float d = maxDiff(whole, shoot("helios44", less, picture));
                check(d > 0.012f, std::string("ten filters: ") + stack[k] + " still counts, " + std::to_string(d));
            }
        }
        // the small mirror in front of a mirror lens
        for (bool best : {false, true}) {
            Settings r = disc; r.best = best;
            const Pic o = shoot("reflexc", r, night({mid}));
            const auto c = measure(o, mid);
            auto at = [&](double x) { return o[(size_t(c.y) * w + size_t(c.x + x)) * 4 + 1]; };
            const float ring = std::max(at(1.4 * c.w), at(-1.4 * c.w));
            check(at(0) < 0.5f * ring && ring > 0.1f, "a mirror lens makes rings: " + std::to_string(at(0)) + " " + std::to_string(ring));
        }
        // discs that point away from the centre stay in one piece at the highest settings
        for (const char* id : {"nikkor50s", "floralbloom"}) {
            Settings r = disc; r.strength = 2; r.mSwirl = 2; r.blur *= 0.3f;
            Params p;
            const Lens& l = db.lenses()[size_t(db.indexOf(id))];
            buildParams(l, r, w, h, true, p, nullptr);
            const int x = w / 12, y = h / 8;
            const Pic o = shoot(id, r, night({{x, y}})), none = shoot(id, r, night({}));
            double in = 0, all = 0;
            for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
                const size_t k = (size_t(j) * w + size_t(i)) * 4 + 1;
                const double add = std::max(o[k] - none[k], 0.0f);
                all += add;
                if (std::hypot(i - x, j - y) < 4 * p.maxCoc + 12) in += add;
            }
            check(all > 1 && in > 0.8 * all, std::string("a stretched disc stays together: ") + id + " " + std::to_string(in / all));
        }
        // the best quality draws a disc without speckles: neighbours hardly differ inside it
        {
            const Pic o = shoot("cookes7", disc, night({mid}));
            const auto c = measure(o, mid);
            float rough = 0;
            for (int y = -int(c.h); y < int(c.h); y++) for (int x = -int(c.w); x < int(c.w); x++) {
                const size_t i = (size_t(int(c.y) + y) * w + size_t(int(c.x) + x)) * 4 + 1;
                rough = std::max(rough, std::fabs(o[i] - o[i + 4 * 4]) / o[i]);
            }
            check(rough < 0.06f, "discs are smooth in the best quality: " + std::to_string(rough));
        }
        // coloured edges do not grow with the disc
        auto fringe = [&](float blur) {
            Settings f = disc; f.mCa = 1; f.blur = blur;
            Params p;
            buildParams(db.lenses()[size_t(db.indexOf("jupiter3"))], f, 1920, 1080, true, p, nullptr);
            float most = 0;
            for (auto& r : p.disc[0]) most = std::max(most, std::fabs(r[0] / r[2] - 1));
            return most;
        };
        check(fringe(1) < 0.6f * fringe(0.2f), "very large blurs keep narrow colour fringes: " + std::to_string(fringe(1)) + " " + std::to_string(fringe(0.2f)));
    }
    {
        Settings s; s.skin = 0; s.highlights = 0; s.transfer = 0; s.blur = 0.8f; s.focus = 0.75f; s.edgeClean = 0;
        Lens l = plain();
        const int w = 200, h = 200;
        Pic in(size_t(w) * h * 4, 0.0f), dep(size_t(w) * h * 4, 0.0f);
        in[(100 * w + 100) * 4 + 1] = 100;
        l.size = 9;                                     // 200 px wide frame: make the disc big enough to measure
        Pic o = render(l, s, in, w, h, &dep);
        double sum = 0, mx = 0, my = 0;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { double v = o[(size_t(y) * w + x) * 4 + 1]; sum += v; mx += v * x; my += v * y; }
        check(std::fabs(sum - 100) < 8, "a point keeps its energy when blurred: " + std::to_string(sum));
        check(std::fabs(mx / sum - 100) < 0.6 && std::fabs(my / sum - 100) < 0.6, "the disc is centred on its point");
        Pic flat(size_t(w) * h * 4, 0.4f);
        for (auto& ln : {std::string("trioplan"), std::string("cseries"), std::string("superspeed1")}) {
            Lens k = db.lenses()[size_t(db.indexOf(ln))];
            Settings b = s; b.mGlow = b.mVeil = b.mVig = b.mColour = b.mGhost = b.mStreak = 0;
            Pic f = render(k, b, flat, w, h, &dep);
            float m = maxDiff(f, flat);
            check(m < 0.02f, ln + ": a flat wall stays flat: " + std::to_string(m));
        }
        // sharp subject in front of blurred lamps
        makeScene(in, dep, w, h, w);
        Settings q = s; q.blur = 0.5f; q.transfer = 1; q.focus = 0.75f;
        o = render(plain(), q, in, w, h, &dep);
        size_t c = (100u * w + 100u) * 4;
        check(std::fabs(o[c] - in[c]) < 2e-3f, "the subject in focus stays untouched");
        q.focusPick = true; q.focusX = 0.5f; q.focusY = 0.5f; q.focus = 0;
        o = render(plain(), q, in, w, h, &dep);
        check(std::fabs(o[c] - in[c]) < 2e-3f, "focus on a point holds that point");
        q.focusX = 0.02f; q.focusY = 0.02f;
        check(std::fabs(render(plain(), q, in, w, h, &dep)[c] - in[c]) < 0.35f, "focus on the background");
    }

    // ---- the controls that point somewhere mean what they say on screen
    {
        const int w = 384, h = 216;
        const Pic wall(size_t(w) * h * 4, 0.5f);
        Settings s; s.strength = 0; s.gradSoft = 0.6f; s.gradPos = 0.5f;
        s.filters[0] = {&fdb.filters()[size_t(fdb.indexOf("gradneutral"))], 0.35f};
        for (float angle : {0.0f, 30.0f, 45.0f, 90.0f, 135.0f, -60.0f}) {
            s.gradAngle = angle;
            const Pic o = render(hel, s, wall, w, h);
            auto lum = [&](int x, int y) { return double(o[(size_t(y) * w + x) * 4 + 1]); };
            double gx = 0, gy = 0;
            for (int y = 60; y < h - 60; y++) for (int x = 60; x < w - 60; x++) { gx -= lum(x + 1, y) - lum(x - 1, y); gy -= lum(x, y + 1) - lum(x, y - 1); }
            const double off = std::remainder(std::atan2(gx, gy) * 180 / 3.14159265 - angle, 360.0);
            check(std::fabs(off) < 2, "a grad tilts by the angle set: " + std::to_string(angle) + " is off by " + std::to_string(off));
        }
        for (float angle : {0.0f, 30.0f, 90.0f, -120.0f}) {          // the seam of the diopter turns the same way
            Settings t; t.diopter = true; t.diopterAngle = angle;
            Params p; buildParams(hel, t, w, h, true, p);
            const double seen = std::atan2(double(p.spX) / w, double(p.spY) / h) * 180 / 3.14159265;
            check(std::fabs(std::remainder(seen - angle - 90, 360.0)) < 0.1, "the seam tilts by the angle set");
        }

        // a long streak goes on growing to the end of the slider
        Pic lamp(size_t(w) * h * 4, 0.1f);
        for (int y = 106; y < 110; y++) for (int x = 2; x < 6; x++) for (int c = 0; c < 3; c++) lamp[(size_t(y) * w + x) * 4 + c] = 1;
        Settings k; k.strength = 0; k.filters[0] = {&fdb.filters()[size_t(fdb.indexOf("streakblue"))], 1.0f};
        double before = 0;
        for (float length : {0.5f, 1.0f, 1.5f, 1.75f, 2.0f}) {
            k.starLength = length;
            const Pic o = render(hel, k, lamp, w, h);
            double reach = 0;
            for (int x = w / 2; x < w; x++) reach += o[(size_t(108) * w + x) * 4 + 2] - 0.1;
            check(reach > before * 1.02 && reach > 0, "a longer streak reaches further: " + std::to_string(length) + " " + std::to_string(reach));
            before = reach;
        }
        // something white and wide in daylight is no lamp
        {
            const int W2 = 640, H2 = 360;
            auto streaks = [&](float radius) {
                Pic day(size_t(W2) * H2 * 4, 0.35f);
                for (int y = 0; y < H2; y++) for (int x = 0; x < W2; x++) if (std::hypot(x - 320, y - 180) < radius) for (int c = 0; c < 3; c++) day[(size_t(y) * W2 + x) * 4 + c] = 0.96f;
                const Pic o = render(hel, [&] { Settings t = k; t.starLength = 1; return t; }(), day, W2, H2);
                return o[(size_t(180) * W2 + 460) * 4 + 2] - day[(size_t(180) * W2 + 460) * 4 + 2];
            };
            const float lamp = streaks(5), cup = streaks(75);
            check(lamp > 0.05f && cup < 0.6f * lamp, "a lamp streaks, a white cup hardly: " + std::to_string(lamp) + " " + std::to_string(cup));
        }

        // The focus point is where it was clicked, also where the lens moved the picture.
        Lens bent = plain(); bent.k1 = 0.25f;
        Settings g; g.focusPick = true;
        Params p, b;
        g.rmDist = 0.6f; g.focusX = 0.1f; g.focusY = 0.85f; g.skin = 0;
        buildParams(bent, g, w, h, true, p);
        Pic map(size_t(w) * h * 4, 0.0f);                 // a small near thing, and where it ends up
        const int mx = int(p.focusX * w), my = int(p.focusY * h);
        for (int y = my - 3; y <= my + 3; y++) for (int x = mx - 3; x <= mx + 3; x++) for (int c = 0; c < 3; c++) map[(size_t(y) * w + x) * 4 + c] = 1;
        Settings look = g; look.blur = 0; look.highlights = 0; look.transfer = 0;
        const Pic o = render(bent, look, map, w, h);
        double sum = 0, ox = 0, oy = 0;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { const double v = o[(size_t(y) * w + x) * 4 + 1]; sum += v; ox += v * (x + 0.5); oy += v * (y + 0.5); }
        check(std::fabs(ox / sum - 0.1 * w) < 1 && std::fabs(oy / sum - 0.85 * h) < 1,
              "focus lands on what is under the point: " + std::to_string(ox / sum - 0.1 * w) + " " + std::to_string(oy / sum - 0.85 * h));
        g.view = VIEW_DEPTH;
        buildParams(bent, g, w, h, true, b);
        check(b.focusX == 0.1f && b.focusY == 0.85f && std::fabs(p.focusX - 0.1f) > 0.004f, "the depth view is not bent");
    }

    // ---- views
    {
        Settings s; s.view = VIEW_SPLIT; s.splitPos = 0.5f;
        Pic o = render(hel, s, scene, W, H, &depth);
        bool same = true; float right = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int c = 0; c < 4; c++) {
            size_t i = (size_t(y) * W + x) * 4 + c;
            if (x < W / 2 - 2) same &= o[i] == scene[i];
            if (x > W / 2 + 2) right = std::max(right, std::fabs(o[i] - scene[i]));
        }
        check(same, "split view: the left side is the untouched original");
        check(right > 0.05f, "split view: the right side is the result");
        s.view = VIEW_DEPTH; s.edgeClean = 0;
        o = render(hel, s, scene, W, H, &depth);
        const size_t face = (size_t(H / 2) * W + W / 2) * 4, sky = (size_t(4) * W + 4) * 4;
        check(std::fabs(o[sky] - depth[sky]) < 1e-3f && o[sky + 1] == o[sky], "depth view shows the map");
        check(o[face + 1] > o[face] + 0.2f, "depth view marks what is sharp in green");
        s.focus = 0; s.focusRange = 0.01f;
        o = render(hel, s, scene, W, H, &depth);
        check(std::fabs(o[face] - 0.75f) < 1e-3f && o[face + 1] == o[face], "and follows the focus");
        s.view = VIEW_MATTE; s.focus = 0.75f;
        o = render(hel, s, scene, W, H, &depth);
        check(std::fabs(o[face] - 0.75f) < 1e-3f && o[face + 1] == o[face] && o[face + 2] == o[face], "black and white view leaves out the green");
        s.view = VIEW_DEPTH;
        s.depthBalance = 0.5f;
        check(render(hel, s, scene, W, H, &depth)[face] > 0.8f, "depth balance brings the middle nearer");
        s.depthBalance = 0; s.depthFar = 0.5f;
        check(std::fabs(render(hel, s, scene, W, H, &depth)[face] - 0.5f) < 1e-3f, "far limit");
        s = Settings{};
        s.view = VIEW_SKIN;
        o = render(hel, s, scene, W, H, &depth);
        check(o[(size_t(H / 2) * W + W / 2) * 4] > 0.8f, "skin mask finds the face");
        check(o[(size_t(4) * W + 4) * 4] < 0.1f, "skin mask leaves the sky alone");
    }
    {   // a sharp red subject before a blurred grey wall: no red outline in the blur
        const int w = 400, h = 200;
        Pic in(size_t(w) * h * 4, 1.0f), map(in.size(), 1.0f);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const size_t i = (size_t(y) * w + x) * 4;
                const bool red = x < w / 2;
                in[i] = red ? 0.9f : 0.3f; in[i + 1] = in[i + 2] = red ? 0.05f : 0.3f;
                // as real maps are: a little soft, and a pixel off
                for (int c = 0; c < 3; c++) map[i + c] = std::min(std::max((float(w / 2) - x + 0.5f) / 2, 0.0f), 1.0f);
            }
        Settings s;
        s.focus = 1; s.focusRange = 0.05f; s.blur = 4; s.edgeClean = 0;
        for (bool draft : {false, true}) {
            s.draft = draft; s.best = !draft;
            Pic o = render(plain(), s, in, w, h, &map);
            float most = 0;
            for (int x = w / 2 + 4; x < w; x++) most = std::max(most, std::fabs(o[(size_t(100) * w + x) * 4] - o[(size_t(100) * w + x) * 4 + 1]));
            check(most < (draft ? 0.1f : 0.02f), std::string("a sharp subject leaves no outline in the blur behind it") + (draft ? ", draft " : " ") + std::to_string(most));
        }
    }
    {   // a depth map is far smaller than the picture, as the built-in one is
        const int w = 960, h = 540, dw = 98, dh = 56;
        Pic big, unused, map(size_t(dw) * dh * 4, 0.25f), out(size_t(w) * h * 4);
        makeScene(big, unused, w, h, w);
        DepthMap d{map.data(), dw, dh, dw};
        for (int v = 0; v <= VIEW_MATTE; v++) {
            Settings s; s.view = v; s.edgeClean = 0;
            renderLens(cpu(), db.lenses()[size_t(db.indexOf("k35"))], s, w, h, {big.data(), w}, {out.data(), w}, &d);
            check(sane(out), "a small depth map, view " + std::to_string(v));
            if (v == VIEW_DEPTH) check(std::fabs(out[0] - 0.25f) < 1e-3f && std::fabs(out[out.size() - 4] - 0.25f) < 1e-3f, "a small depth map fills the depth view");
        }
    }
    {   // light skin, deep skin and a blue shirt, as each camera's log records them
        const struct { int transfer; float rgb[3][3]; } camera[] = {
            {4, {{0.4570f, 0.4206f, 0.3919f}, {0.3368f, 0.2689f, 0.2069f}, {0.2928f, 0.3389f, 0.3925f}}},
            {5, {{0.5176f, 0.4728f, 0.4364f}, {0.3989f, 0.3161f, 0.2300f}, {0.3376f, 0.3961f, 0.4560f}}},
            {6, {{0.3793f, 0.3510f, 0.3129f}, {0.2799f, 0.2324f, 0.1599f}, {0.2417f, 0.2730f, 0.3332f}}},
            {7, {{0.5421f, 0.5003f, 0.4598f}, {0.4202f, 0.3447f, 0.2538f}, {0.3534f, 0.4103f, 0.4769f}}},
            {8, {{0.5139f, 0.4860f, 0.4484f}, {0.4202f, 0.3670f, 0.2682f}, {0.3624f, 0.3991f, 0.4672f}}},
            {9, {{0.5448f, 0.5098f, 0.4667f}, {0.4270f, 0.3627f, 0.2616f}, {0.3745f, 0.4173f, 0.4888f}}},
        };
        for (auto& k : camera) for (int i = 0; i < 3; i++) {
            Pic flat(size_t(W) * H * 4, 1.0f);
            for (size_t p = 0; p < flat.size(); p++) if (p % 4 < 3) flat[p] = k.rgb[i][p % 4];
            Settings s; s.transfer = k.transfer; s.view = VIEW_SKIN;
            const float m = render(plain(), s, flat, W, H)[(size_t(H / 2) * W + W / 2) * 4];
            check(i < 2 ? m > 0.8f : m < 0.1f, "skin mask in encoding " + std::to_string(k.transfer) + ", colour " + std::to_string(i) + ": " + std::to_string(m));
        }
    }
    {   // skin of many tones, as it is and in a flat grade, and things that are not skin
        const struct { const char* name; int r, g, b; bool skin; } things[] = {
            {"fair", 234, 218, 186, true}, {"light", 194, 150, 130, true}, {"tan", 215, 189, 150, true}, {"brown", 160, 126, 86, true}, {"dark brown", 130, 92, 67, true},
            {"dark", 115, 82, 68, true}, {"deep", 96, 65, 52, true}, {"deepest", 58, 49, 42, true}, {"flushed", 214, 150, 132, true},
            {"white", 235, 235, 235, false}, {"grey", 128, 128, 128, false}, {"red", 200, 30, 30, false}, {"yellow", 230, 200, 40, false}, {"green", 70, 130, 60, false},
            {"sky", 110, 160, 220, false}, {"blue", 60, 90, 170, false}, {"purple", 120, 70, 160, false}};
        for (auto& t : things) for (bool lifted : {false, true}) {
            Pic one(size_t(W) * H * 4, 1.0f);
            const float rgb[3] = {t.r / 255.0f, t.g / 255.0f, t.b / 255.0f};
            for (size_t i = 0; i < one.size(); i++) if (i % 4 < 3) one[i] = lifted ? 0.12f + 0.56f * std::pow(rgb[i % 4], 0.8f) : rgb[i % 4];
            Settings s; s.transfer = 1; s.view = VIEW_SKIN;
            const float m = render(plain(), s, one, W, H)[(size_t(H / 2) * W + W / 2) * 4];
            check(t.skin ? m > (lifted ? 0.3f : 0.5f) : m < 0.1f, std::string("skin mask, ") + t.name + (lifted ? ", flat: " : ": ") + std::to_string(m));
        }
    }
    {   // a warm lens turns a face, unless skin is protected
        Lens l = db.lenses()[size_t(db.indexOf("aeroektar"))];
        Settings s; s.mVig = 0; s.mGhost = 0;
        auto ratio = [&](float skin) { s.skin = skin; Pic o = render(l, s, scene, W, H, &depth); size_t c = (size_t(H / 2) * W + W / 2) * 4; return o[c + 2] / o[c]; };
        float orig = 0.48f / 0.80f;
        check(std::fabs(ratio(1) - orig) < 0.5f * std::fabs(ratio(0) - orig), "skin protection holds the face colour");
    }

    // ---- lens removal undoes distortion
    {
        Settings s; s.skin = 0; s.blur = 0; s.transfer = 0; s.highlights = 0;
        Lens l = plain();
        Pic smooth(size_t(W) * H * 4, 1.0f);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int c = 0; c < 3; c++)
            smooth[(size_t(y) * W + x) * 4 + c] = 0.5f + 0.3f * std::sin(x * 0.07f) * std::cos(y * 0.06f);
        Pic same = render(l, s, smooth, W, H);
        s.rmVig = 0.5f;
        Pic v = render(l, s, smooth, W, H);
        check(v[0] > same[0] * 1.3f, "vignette removal lifts the corners");
        check(std::fabs(v[(size_t(H / 2) * W + W / 2) * 4] - smooth[(size_t(H / 2) * W + W / 2) * 4]) < 1e-3f, "and leaves the centre");
    }

    // ---- hostile input and odd sizes
    {
        Pic bad = scene;
        bad[400] = NAN; bad[9001] = INFINITY; bad[20002] = -INFINITY; bad[30000] = 1e30f; bad[12000] = -5;
        for (int t : {0, 1, 4, 5, 6, 7})
            for (const char* id : {"helios40", "toddao", "kowasph"}) {
                Settings s; s.transfer = t;
                Pic o = render(db.lenses()[size_t(db.indexOf(id))], s, bad, W, H, &depth);
                check(sane(o, 1e6f), std::string("survives broken pixels: ") + id + " " + std::to_string(t));
            }
        for (auto sz : {std::pair<int, int>{1, 1}, {2, 2}, {5, 3}, {17, 9}, {33, 129}, {301, 7}, {127, 241}}) {
            Pic in, dep;
            makeScene(in, dep, sz.first, sz.second, sz.first);
            for (const char* id : {"cseries", "projection", "kowasph"}) {
                Settings s; s.strength = 2;
                check(sane(render(db.lenses()[size_t(db.indexOf(id))], s, in, sz.first, sz.second, &dep)), "odd size " + std::to_string(sz.first) + "x" + std::to_string(sz.second));
            }
        }
        Settings s; s.centreX = 0.5f; s.centreY = -0.5f; s.strength = 2;
        check(sane(render(hel, s, scene, W, H, &depth)), "lens whack to the corner");
    }

    // ---- measured textures inside the discs, and falloff per stop
    {
        const std::string one = "@family a\nx | X | G | a | stops=f1.4,2-16\n@measured x | ";
        for (const char* bad : {"disc=1,1,1", "disc=1,1,1,1,1,1,1,1,1", "disc=1,1,1,x,1,1,1,1", "disc=0,1,1,1,1,1,1,1", "fall=1,1", "fall=1,1,1,-1"}) {
            LensDb t; std::vector<std::string> e;
            t.parse(one + bad + " | test\n", &e);
            check(!e.empty(), std::string("a bad measurement is refused: ") + bad);
        }
        LensDb t; std::vector<std::string> e;
        check(t.parse(one + "vig=1 vigp=2 fall=0.8,0.4,0.2,0.1 | test\n", &e) && e.empty(), "falloff per stop loads");
        const Lens& f = t.lenses()[0];
        check(f.closed.size() == 4 && std::fabs(f.closed[1].vig - 0.4f) < 1e-5f && std::fabs(f.closed[3].vig - 0.1f) < 1e-5f, "falloff per stop is used");

        const int w = 240, h = 135;
        Settings s; s.skin = 0; s.highlights = 0; s.transfer = 0; s.blur = 0.8f; s.focus = 1; s.focusRange = 0; s.edgeClean = 0; s.best = true;
        // light near the edge of the disc of a lamp at x, away from and towards the centre of the picture, over that in its middle
        auto edges = [&](const std::string& traits, int x, float& out, float& in) {
            LensDb d; d.parse("@family a\nx | X | G | a | size=4\n@measured x | " + traits + " | test\n");
            Pic pic(size_t(w) * h * 4, 0.0f), dep(pic.size(), 0.0f);
            pic[(size_t(h / 2) * w + size_t(x)) * 4 + 1] = 100;
            const Pic o = render(d.lenses()[0], s, pic, w, h, &dep);
            auto at = [&](int i) { return o[(size_t(h / 2) * w + size_t(i)) * 4 + 1]; };
            int l = x, r = x;
            while (l > 0 && at(l - 1) > 0.2f * at(x)) l--;
            while (r < w - 1 && at(r + 1) > 0.2f * at(x)) r++;
            check(r - l > 16, "the disc is big enough to look at");
            float a = 0, b = 0;
            for (int i = 0; i < 5; i++) { a = std::max(a, at(r - i)); b = std::max(b, at(l + i)); }
            out = a / at(x); in = b / at(x);
        };
        float out, in;
        edges("disc=2,1.6,1.2,1,0.9,0.8,0.7,0.6", w / 2, out, in);
        check(out < 0.8f && in < 0.8f, "a measured bright centre: " + std::to_string(out) + " " + std::to_string(in));
        edges("disc=0.6,0.6,0.7,0.8,0.9,1.2,1.6,2", w / 2, out, in);
        check(out > 1.25f && in > 1.25f, "a measured bright rim: " + std::to_string(out) + " " + std::to_string(in));
        // a lamp of a single pixel leaves no speckles
        for (bool best : {false, true}) for (float size : {0.8f, 1.6f, 4.0f}) {
            Lens k = plain(); k.size = size; k.loca = 0;
            Settings q = s; q.best = best;
            Params p;
            buildParams(k, q, w, h, true, p, nullptr);
            Pic pic(size_t(w) * h * 4, 0.0f), dep(pic.size(), 0.0f);
            pic[(size_t(h / 2) * w + w / 2) * 4 + 1] = 100;
            const Pic o = render(k, q, pic, w, h, &dep);
            const int m = std::max(1, int(p.maxCoc * 0.55f));
            float low = FLT_MAX, high = 0;
            for (int y = -m; y <= m; y++) for (int x = -m; x <= m; x++) if (x * x + y * y <= m * m) {
                const float v = o[(size_t(h / 2 + y) * w + size_t(w / 2 + x)) * 4 + 1];
                low = std::min(low, v); high = std::max(high, v);
            }
            check(high < 1.45f * low, "no speckles in a disc of " + std::to_string(p.maxCoc) + ": " + std::to_string(low) + " " + std::to_string(high));
        }
        edges("rim=0 arc=1", w / 2, out, in);
        check(std::fabs(out - in) < 0.08f, "no one-sided edge in the middle of the picture: " + std::to_string(out) + " " + std::to_string(in));
        float out2, in2;
        edges("rim=0 arc=1", w * 5 / 6, out, in);
        edges("rim=0 arc=-1", w * 5 / 6, out2, in2);
        check((out - in) * (out2 - in2) < 0 && std::fabs(out - in) > 0.12f && std::fabs(out2 - in2) > 0.12f,
              "one side of the disc is brighter towards the corner: " + std::to_string(out) + " " + std::to_string(in) + " " + std::to_string(out2) + " " + std::to_string(in2));
    }

    // ---- the look must not depend on resolution
    {
        auto mean = [&](int k) {
            Pic in, dep;
            makeScene(in, dep, 240, 136, 240);
            Pic big(size_t(240 * k) * (136 * k) * 4), bd(big.size());
            for (int y = 0; y < 136 * k; y++) for (int x = 0; x < 240 * k; x++) for (int c = 0; c < 4; c++) {
                big[(size_t(y) * 240 * k + x) * 4 + c] = in[(size_t(y / k) * 240 + x / k) * 4 + c];
                bd[(size_t(y) * 240 * k + x) * 4 + c] = dep[(size_t(y / k) * 240 + x / k) * 4 + c];
            }
            Pic o = render(db.lenses()[size_t(db.indexOf("k35"))], Settings{}, big, 240 * k, 136 * k, &bd);
            // average back down
            Pic r(size_t(240) * 136 * 4, 0.0f);
            for (int y = 0; y < 136 * k; y++) for (int x = 0; x < 240 * k; x++) for (int c = 0; c < 4; c++)
                r[(size_t(y / k) * 240 + x / k) * 4 + c] += o[(size_t(y) * 240 * k + x) * 4 + c] / (k * k);
            return r;
        };
        Pic a = mean(2), b = mean(4);
        double d = 0; for (size_t i = 0; i < a.size(); i++) d += std::fabs(a[i] - b[i]);
        check(d / a.size() < 0.012, "same look at double resolution: " + std::to_string(d / a.size()));
    }

    // ---- drafts of very large frames, which are halved more than once
    {
        GpuHost gpu;
        for (auto sz : {std::pair<int, int>{4098, 40}, {4097, 33}, {6144, 40}, {8192, 40}, {12289, 40}, {40, 8640}}) {
            const int w = sz.first, h = sz.second;
            Pic in(size_t(w) * h * 4, 1.0f);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++)
                in[(size_t(y) * w + x) * 4 + c] = 0.5f + 0.3f * std::sin(0.003f * float(x + y) + c);
            Lens l = plain(); l.veil = 0.001f;
            Settings s; s.draft = true; s.blur = 0; s.skin = 0;
            const std::string what = "a draft of " + std::to_string(w) + "x" + std::to_string(h);
            Pic o = render(l, s, in, w, h);
            check(maxDiff(o, in) < 0.03f, what + " is still the picture: " + std::to_string(maxDiff(o, in)));
            if (!gpu.queue) continue;
            Workspace ws(gpu.backend());
            auto from = gpu.make(in.data(), in.size() * 4), to = gpu.make(nullptr, in.size() * 4);
            renderLens(ws, l, s, w, h, {from, w}, {to, w}, nullptr);
            Pic g(in.size()); gpu.get(g.data(), to, g.size() * 4);
            check(maxDiff(g, o) < 2e-3f, what + ", graphics card");
        }
    }

    // ---- noise just below black stays small
    for (int t : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}) {
        Pic in(size_t(W) * H * 4, 1.0f);
        const float black = t == 4 || t == 0 ? 0.0f : t == 5 ? 0.092809f : t == 6 ? 0.0928641f : t == 7 ? 95 / 1023.0f : t == 8 ? 0.0729055f : t == 9 ? 0.125f : 0.0f;
        for (int i = 0; i < W * H; i++) for (int c = 0; c < 3; c++) in[size_t(i) * 4 + c] = black + (i * 7 % 5 - 2) * 0.004f;
        Lens l = plain(); l.contrast = -0.25f; l.glow = 0.1f;
        Settings s; s.transfer = t; s.blur = 0; s.skin = 0;
        const Pic o = render(l, s, in, W, H);
        float low = 1, high = -1;
        for (size_t i = 0; i < o.size(); i++) if (i % 4 != 3) { low = std::min(low, o[i] - black); high = std::max(high, o[i] - black); }
        check(low > -0.06f && std::fabs(low + high) < 0.03f, "noise around black, footage " + std::to_string(t) + ": " + std::to_string(low) + " " + std::to_string(high));
    }

    // ---- a camera on its side sees the same through its lens
    for (const char* id : {"helios44", "trioplan100", "canonltm095"}) if (db.indexOf(id) >= 0) {
        const int w = 480, h = 270;
        Pic in, dep;
        makeScene(in, dep, w, h, w);
        auto turned = [](const Pic& p, int w, int h) {
            Pic r(p.size());
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 4; c++) r[(size_t(x) * h + y) * 4 + c] = p[(size_t(y) * w + x) * 4 + c];
            return r;
        };
        const Lens& l = db.lenses()[size_t(db.indexOf(id))];
        const Pic dt = turned(dep, w, h), a = render(l, Settings{}, in, w, h, &dep), b = turned(render(l, Settings{}, turned(in, w, h), h, w, &dt), h, w);
        double d = 0; for (size_t i = 0; i < a.size(); i++) d += std::fabs(a[i] - b[i]);
        check(d / a.size() < 0.004, std::string("the same in an upright picture: ") + id + " " + std::to_string(d / a.size()));
    }

    // ---- depth helpers
    {
        int w, h;
        depth::inputSize(3840, 2160, false, w, h);
        check(w % 28 == 0 && h % 28 == 0 && w == 1540 && h == 868, "depth input size");
        {   // a soft edge in the map, three pixels beside the one in the picture
            const int pw = 80, ph = 40;
            Pic two(size_t(pw) * ph * 4, 1.0f);
            for (int y = 0; y < ph; y++) for (int x = 0; x < pw; x++) for (int c = 0; c < 3; c++) two[(size_t(y) * pw + x) * 4 + c] = x < 40 ? 0.2f : 0.6f;
            std::vector<float> z(size_t(pw / 2) * ph / 2);
            for (size_t i = 0; i < z.size(); i++) z[i] = std::min(std::max((22.5f - float(i % (pw / 2))) / 4, 0.0f), 1.0f);
            const auto fit = depth::fitToPicture(two, pw, ph, z, pw / 2, ph / 2, 1);
            const float* row = &fit[size_t(20) * pw];
            check(fit.size() == size_t(pw) * ph && row[38] > 0.9f && row[42] < 0.1f && row[5] == 1 && row[75] == 0, "the depth map's edge moves onto the picture's");
            for (size_t i = 0; i < z.size(); i++) z[i] = float(i % (pw / 2)) / (pw / 2);
            const auto slope = depth::fitToPicture(two, pw, ph, z, pw / 2, ph / 2, 5);
            check(std::fabs(slope[size_t(20) * pw + 39] - 0.4875f) < 0.01f, "a slope stays a slope");
        }
        depth::inputSize(100, 4000, true, w, h);
        check(w >= 14 && h == 588, "depth input size, very tall");
        std::vector<float> one(96 * 54 * 4, 0.4f), grain = one, moved = one;
        for (size_t i = 0; i < one.size(); i++) grain[i] += i % 2 ? 0.005f : -0.005f;
        for (int y = 20; y < 32; y++) for (int x = 40; x < 52; x++) for (int c = 0; c < 3; c++) moved[(y * 96 + x) * 4 + c] = 0.9f;
        check(depth::alike(one, grain) && !depth::alike(one, moved), "a draft keeps the depth map of a still shot, not of a moving one");
        // while a shot plays a draft may use the map of a moment ago, but not one from before a cut
        const int dw = 294, dh = 168;
        Pic wide, unused;
        makeScene(wide, unused, dw + 40, dh, dw + 40);
        auto from = [&](int left, bool other) {
            std::vector<float> v(size_t(dw) * dh * 4);
            for (int y = 0; y < dh; y++) for (int x = 0; x < dw; x++) for (int c = 0; c < 4; c++) {
                const float f = std::min(wide[(size_t(other ? dh - 1 - y : y) * (dw + 40) + (other ? dw - 1 - x : x) + left) * 4 + c], 1.0f);
                v[(size_t(y) * dw + x) * 4 + c] = other && c < 3 ? 1 - f : f;
            }
            return v;
        };
        check(depth::sameShot(from(0, false), from(4, false), dw, dh) && !depth::sameShot(from(0, false), from(0, true), dw, dh), "a moving shot is told from a cut");
        {   // that map goes along with what moved since: a textured square crosses a still wall
            auto picture = [&](int left) {
                std::vector<float> v(size_t(dw) * dh * 4, 1);
                for (int y = 0; y < dh; y++) for (int x = 0; x < dw; x++) {
                    const bool in = x >= left && x < left + 80 && y >= 50 && y < 130;
                    const int u = in ? x - left : x, k = (u * 7919 + y * 104729 + (in ? 13 : 0)) % 97;
                    for (int c = 0; c < 3; c++) v[(size_t(y) * dw + x) * 4 + c] = (in ? 0.6f : 0.2f) + 0.002f * float(k);
                }
                return v;
            };
            auto map = [&](int left) {
                std::vector<float> z(size_t(dw) * dh);
                for (int y = 0; y < dh; y++) for (int x = 0; x < dw; x++) z[size_t(y) * dw + x] = x >= left && x < left + 80 && y >= 50 && y < 130;
                return z;
            };
            auto wrong = [&](const std::vector<float>& z, const std::vector<float>& want) {
                int n = 0;
                for (size_t i = 0; i < z.size(); i++) n += std::fabs(z[i] - want[i]) > 0.5f;
                return n;
            };
            const auto p = picture(100), q = picture(112);
            const auto way = depth::motionBetween(p, q, dw, dh);
            const auto there = depth::follow(map(100), p, q, dw, dh, way, 1);
            check(wrong(map(100), map(112)) == 1920 && wrong(there, map(112)) < 160, "a draft's depth map follows what moves: " + std::to_string(wrong(there, map(112))));
            const auto on = depth::carryOn(there, dw, dh, way, 0.5f);
            check(wrong(on, map(118)) < 640, "and goes on the same way for a moment: " + std::to_string(wrong(on, map(118))));
            check(depth::follow(map(100), p, p, dw, dh, depth::motionBetween(p, p, dw, dh), 1) == map(100), "a still picture keeps its depth map as it is");
        }
        auto a = std::make_shared<depth::Map>(); a->w = 4; a->h = 1; a->z = {0, 1, 2, 3}; a->lo = 0; a->hi = 3;
        auto b = std::make_shared<depth::Map>(*a); b->z = {0.1f, 1.1f, 2.1f, 0};
        auto r = depth::stabilise(a, {b}, 1);
        check(std::fabs(r[12] - 1) < 0.01f, "smoothing ignores the past where things moved");
        check(r[4] > 1 / 3.0f && r[4] < 1.1f / 3, "smoothing blends steady areas");
        check(!depth::problem().empty(), "a missing depth map file is explained, not fatal");
    }

    // ---- the drawing of the filter order
    {
        const auto& all = fdb.filters();
        check(drawFilters({}, 500, 7, 17).shapes.empty() && filterOrder({}) == "No filters", "no filters, no drawing");
        for (size_t first = 0; first < all.size(); first += 5) for (int count = 1; count <= kFilterSlots; count++) {
            std::vector<Placed> some;
            for (int i = 0; i < count; i++) some.push_back({i + 1, &all[(first + size_t(i)) % all.size()]});
            for (float wide : {300.0f, 500.0f, 900.0f, 1900.0f}) for (float line : {0.0f, 17.0f}) {
                const Drawing d = drawFilters(some, wide, 7, line);
                const std::string what = std::to_string(count) + " filters in " + std::to_string(int(wide)) + ": ";
                bool inside = d.w <= wide + 0.5f && d.w > 0 && d.h > 0;
                std::vector<const Shape*> names;
                for (auto& s : d.shapes) {
                    const float half = s.kind == Shape::TEXT ? 3.5f * float(s.text.size()) : 0;
                    for (size_t i = 0; i < s.x.size(); i++) inside = inside && s.x[i] - half >= -1 && s.x[i] + half <= d.w + 1 && s.y[i] >= 0 && s.y[i] <= d.h;
                    if (s.kind == Shape::TEXT && s.text != "Lens") names.push_back(&s);
                }
                check(inside, what + "nothing sticks out");
                check(names.empty() || (line > 0 && names.size() == some.size()), what + "every name or none");
                bool clear = true, ordered = true;
                for (size_t i = 0; i < names.size(); i++) {
                    ordered = ordered && names[i]->text == some[i].filter->name && (!i || names[i]->x[0] > names[i - 1]->x[0]);
                    for (size_t j = 0; j < i; j++)
                        clear = clear && (names[i]->y[0] != names[j]->y[0] || names[i]->x[0] - names[j]->x[0] >= 3.5f * float(names[i]->text.size() + names[j]->text.size()));
                }
                check(clear && ordered, what + "names in order, none over another");
            }
        }
    }

    // ---- the graphics card gives the same picture
    GpuHost cl;
    if (cl.queue) {
        Workspace ws(cl.backend());
        const size_t n = scene.size() * 4;
        auto a = cl.make(scene.data(), n), b = cl.make(nullptr, n), d = cl.make(depth.data(), n);
        DepthMap dm{d, W, H, W};
        Settings off; off.strength = 0;
        renderLens(ws, hel, off, W, H, {a, W}, {b, W}, &dm);
        Pic g(scene.size()); cl.get(g.data(), b, n);
        check(maxDiff(g, scene) == 0, "graphics card: strength 0 is bit-exact");
        // large frames take shortcuts of their own
        const int bw = 2560, bh = 720;
        Pic big, bigDepth;
        makeScene(big, bigDepth, bw, bh, bw);
        auto ba = cl.make(big.data(), big.size() * 4), bb = cl.make(nullptr, big.size() * 4), bd = cl.make(bigDepth.data(), big.size() * 4);
        DepthMap bdm{bd, bw, bh, bw};
        for (const char* id : {"helios44", "cineovision"}) for (float blur : {0.0f, 0.3f}) {
            const Lens& l = db.lenses()[size_t(db.indexOf(id))];
            Settings s; s.blur = blur;
            const Pic c = render(l, s, big, bw, bh, &bigDepth);
            renderLens(ws, l, s, bw, bh, {ba, bw}, {bb, bw}, &bdm);
            Pic o(big.size()); cl.get(o.data(), bb, o.size() * 4);
            const float m = maxDiff(c, o);
            // rounding can tip a pixel over to more samples or fewer, which shows in the third decimal
            const size_t off = apart(c, o, 2e-3f);
            check(m < 1e-2f && off <= 20, std::string(id) + ", large frame: graphics card matches processor: " + std::to_string(m) + ", " + std::to_string(off) + " pixels apart");
        }
    } else std::printf("note: no graphics card, skipped the graphics card checks\n");
    return report();
}
