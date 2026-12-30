#include "controls.h"
#include "lensmenu.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>

extern const char* const kLensData;
extern const char* const kFilterData;

namespace panel {
namespace {

std::string gFolder;

template <class Db> Db loadLibrary(const char* file, const char* builtIn) {
    Db x;
    std::ifstream f(gFolder + "/" + file);
    std::stringstream s;
    s << f.rdbuf();
    if (!f || !x.parse(s.str())) x.parse(builtIn);
    return x;
}
const LensDb& db() { static const LensDb d = loadLibrary<LensDb>("lenses.txt", kLensData); return d; }
const FilterDb& filterDb() { static const FilterDb d = loadLibrary<FilterDb>("filters.txt", kFilterData); return d; }

const char* const kFirstLens = "helios44";
std::string lightName(int i, const char* part = "") { return "light" + std::to_string(i + 1) + part; }
std::string filterMenu(int slot) { return "filter" + std::to_string(slot + 1); }
const float kFilterStrengths[] = {0.18f, 0.35f, 0.6f, 1.0f, 1.7f};      // 1/8, 1/4, 1/2, 1, 2

unsigned hashOf(const std::string& s) {
    unsigned h = 2166136261u;
    for (char c : s) h = (h ^ unsigned(static_cast<unsigned char>(c))) * 16777619u;
    return h;
}
// Identifies a lens or filter in a saved project. 24 bits survive any slider.
double keyOf(const std::string& id) { return id.empty() ? 0 : double((hashOf(id) ^ (hashOf(id) >> 24)) & 0xFFFFFF); }

const LensMenus& menus() { static const LensMenus m(db(), kFirstLens); return m; }
using Place = LensMenus::Place;
// Where a lens is in the menus. Under a million is from before there were manufacturers.
double codeOf(const Place& p) { return 1000000 + ((p.type * 64 + p.maker) * 32 + p.set) * 16 + p.focal; }
int lensOf(double key) {
    for (size_t i = 0; i < db().lenses().size(); i++) if (keyOf(db().lenses()[i].id) == key) return int(i);
    return -1;
}
int clampTo(double v, size_t n) { return std::min(std::max(int(std::lround(v)), 0), int(n) - 1); }

struct Panel {
    std::vector<Control> list;
    std::map<std::string, int> index;

    Control& add(const std::string& id, int number, Type t, const std::string& label) {
        index[id] = int(list.size());
        Control c;
        c.id = id; c.number = number; c.type = t; c.label = label;
        list.push_back(c);
        return list.back();
    }
    void slider(const char* id, int n, const char* label, double def, double lo, double hi) {
        Control& c = add(id, n, SLIDER, label);
        c.def = def; c.lo = lo; c.hi = hi;
    }
    void check(const char* id, int n, const char* label, bool reacts = false, bool on = false) { Control& c = add(id, n, CHECK, label); c.reacts = reacts; c.def = on; c.hi = 1; c.animates = false; }
    void menu(const std::string& id, int n, const std::string& label, std::vector<std::string> options, int def, bool reacts = false) {
        Control& c = add(id, n, MENU, label);
        c.options = std::move(options); c.def = def; c.hi = double(c.options.size()) - 1; c.reacts = reacts; c.animates = false;
    }
    void hidden(const std::string& id, int n, double def) { Control& c = add(id, n, HIDDEN, id); c.def = def; c.hi = 16777215; c.animates = false; }
    void point(const char* id, int n, const char* label, double def) { Control& c = add(id, n, POINT, label); c.def = def; c.hi = 1; }
    void open(const char* id, int n, const char* label, bool closed) { add(id, n, GROUP, label).closed = closed; }
    void close(int n) { add("end" + std::to_string(n), n, GROUP_END, ""); }

    Panel() {
        // number 601 had Auto, Full, Draft and Best, in group 600 to 699; projects with it open as Best
        menu("pictureQuality", 602, "Quality", {"Best", "Draft"}, QUALITY_BEST, true);
        add("qualityNote", 603, BUTTON, "DRAFT WILL AFFECT THE FINAL RENDER QUALITY");
        menu("footage", 19, "Footage", {"Linear", "Rec.709 (Gamma 2.4)", "Gamma 2.2", "sRGB", "DaVinci Intermediate", "ARRI LogC3",
                                        "ARRI LogC4", "Sony S-Log3", "ACEScct", "Panasonic V-Log"}, 1);
        menu("view", 17, "View", {"Result", "Split: Original and Result", "Depth and Focus (Green Is Sharp)", "Skin Mask", "Flares Only", "Depth Map (Black and White)"}, 0, true);
        slider("splitPos", 18, "Split Position", 50, 0, 100);

        open("lensGroup", 26, "Lens", false);
        check("useLens", 21, "Use Lens", true, true);
        // numbers 2 to 5 belonged to earlier menus; 24 to the focal length menu; 20, 23, 321 and 322 to halation, which is gone
        int maker = 6;
        for (auto& m : menus().menus()) {
            const int number = m.id == "lensType" ? 1 : m.label == "Manufacturer" ? maker++ : 1000 + int(hashOf(menus().isIris(m.id) ? "dial" + m.id : m.id) % 8999);   // "dial" keeps them all apart
            menu(m.id, number, m.label, m.options, m.start, true);
        }
        const Place start = menus().read([&](const std::string& n) { return int(list[size_t(index.at(n))].def); });
        hidden("lensPlace", 10, codeOf(start));
        hidden("lensKey", 11, keyOf(db().lenses()[size_t(menus().lens(start))].id));
        hidden("lensEdition", 25, 0);
        add("previous", 12, BUTTON, "Previous Lens").reacts = true;
        add("next", 13, BUTTON, "Next Lens").reacts = true;
        slider("strength", 14, "Lens Strength", 100, 0, 200);
        slider("skin", 16, "Protect Skin", 35, 0, 100);
        add("lensNote", 711, BUTTON, "Not affiliated with or endorsed by the lens makers");
        close(27);

        open("depthGroup", 100, "Depth and Focus", false);
        check("useBlur", 22, "Use Background Blur", true, true);
        slider("blur", 15, "Background Blur", 30, 0, 100);
        check("focusPick", 101, "Pick Focus in Monitor", false);
        point("focusPoint", 102, "Focus Point", 0.5);
        slider("focus", 103, "Focus Distance", 75, 0, 100);
        slider("focusRange", 104, "Focus Range", 20, 0, 100);
        menu("depthSource", 401, "Depth Map", {"Built-in", "Off"}, 0, true);
        check("showDepth", 105, "Show Depth Map", true);
        slider("depthFar", 403, "Black Point (Far)", 0, 0, 99);
        slider("depthNear", 402, "White Point (Near)", 100, 1, 100);
        slider("depthBalance", 406, "Midtones", 0, -100, 100);
        slider("edgeClean", 404, "Edge Cleanup", 50, 0, 100);
        slider("depthSmooth", 405, "Flicker Smoothing", 50, 0, 100);
        close(199);

        open("traits", 300, "Fine Tune", true);
        slider("highlights", 301, "Highlight Boost", 50, 0, 150);
        int n = 303;
        for (auto& t : {std::make_pair("mSwirl", "Swirl"), {"mBokeh", "Blur Character"}, {"mSqueeze", "Oval Blur"}, {"mGlow", "Glow"},
                        {"mVeil", "Haze"}, {"", ""}, {"", ""}, {"mSoft", "Soft Edges"},
                        {"mCa", "Color Fringing"}, {"mDist", "Distortion"}, {"mVig", "Vignette"}, {"mColour", "Glass Color"},
                        {"mBreathe", "Focus Breathing"}})
            if (const int at = n++; *t.first) slider(t.first, at, t.second, 100, 0, 300);      // the gap: two are with the flares
        point("centre", 320, "Lens Center", 0.5);
        slider("rmDist", 501, "Remove Distortion", 0, -100, 100);
        slider("rmVig", 502, "Remove Vignette", 0, 0, 100);
        slider("rmCa", 503, "Remove Color Fringing", 0, -100, 100);
        close(399);

        open("flareGroup", 900, "Flares", true);
        check("useFlares", 907, "Use Flares", true, true);
        menu("flareMode", 901, "Flares From", {"Auto: Real Lights", "Manual: Your Lights", "Both"}, FLARES_AUTO, true);
        slider("flareThreshold", 302, "Light Threshold", 50, 0, 100);
        slider("mStreak", 308, "Streaks", 100, 0, 300);
        slider("streakLength", 902, "Streak Length", 100, 0, 200);
        slider("mGhost", 309, "Ghosts and Rings", 100, 0, 300);
        slider("flareHue", 903, "Flare Color Shift", 0, -180, 180);
        hidden("lightCount", 906, 1);
        add("addLight", 904, BUTTON, "Add Light").reacts = true;
        add("removeLight", 905, BUTTON, "Remove Light").reacts = true;
        for (int i = 0; i < kLights; i++) {
            const int at = 910 + 10 * i;                                 // 910 to 987
            const std::string label = "Light " + std::to_string(i + 1);
            point(lightName(i).c_str(), at, label.c_str(), kLightPlaces[i]);
            menu(lightName(i, "Kind"), at + 1, label + " Source", {"Light in the Picture", "Always On"}, LIGHT_PICTURE, true);
            slider(lightName(i, "Size").c_str(), at + 2, (label + " Size").c_str(), 20, 1, 100);
            slider(lightName(i, "Reach").c_str(), at + 7, (label + " Reach").c_str(), 40, 0, 100);
            slider(lightName(i, "Gain").c_str(), at + 3, (label + " Brightness").c_str(), 100, 0, 400);
            slider(lightName(i, "Warm").c_str(), at + 4, (label + " Warmth").c_str(), 0, -100, 100);
            slider(lightName(i, "Streak").c_str(), at + 5, (label + " Streaks").c_str(), 100, 0, 200);
            slider(lightName(i, "Ghost").c_str(), at + 6, (label + " Ghosts").c_str(), 100, 0, 200);
        }
        close(999);

        open("filterGroup", 200, "Filters", true);
        std::vector<std::string> names{"None"};
        for (auto& f : filterDb().filters()) names.push_back(f.group + ": " + f.name);
        check("useFilters", 230, "Use Filters", true, true);
        add("filterArt", 234, ART, "Filter Order").animates = false;
        for (int i = 0; i < kFilterSlots; i++) {
            const std::string id = filterMenu(i), label = "Filter " + std::to_string(i + 1);
            const int n = i < 2 ? 201 + 10 * i : 800 + 10 * (i - 2);     // numbers in between are taken
            menu(id, n, i ? label : label + " (Front)", names, 0, true);
            hidden(id + "Place", n + 1, 0);
            hidden(id + "Key", n + 2, 0);
            menu(id + "Strength", n + 3, label + " Strength", {"1/8", "1/4", "1/2", "1", "2"}, 2);
        }
        hidden("filterCount", 231, kFirstSlots);
        add("addFilter", 232, BUTTON, "Add Filter").reacts = true;
        add("removeFilter", 233, BUTTON, "Remove Filter").reacts = true;
        slider("starAngle", 221, "Star Angle", 45, 0, 180);
        slider("starLength", 222, "Star Length", 100, 0, 200);
        slider("gradPos", 223, "Grad Position", 60, 0, 100);
        slider("gradAngle", 224, "Grad Angle", 0, -180, 180);
        slider("gradSoft", 225, "Grad Softness", 40, 0, 100);
        check("diopter", 226, "Split Diopter", true);
        slider("diopterFocus", 227, "Diopter Focus", 10, 0, 100);
        slider("diopterPos", 228, "Diopter Position", 50, 0, 100);
        slider("diopterAngle", 229, "Diopter Angle", 0, -180, 180);
        close(299);

        // Groups 400, 500 and 710 are gone, with their ends 499, 599 and 799.
        // Always "b". Shows where a host counts menu entries from, and that it
        // numbers the controls the way we do.
        menu("probe", 700, "probe", {"a", "b", "c"}, 1);
        list.back().type = PROBE;
    }
};
const Panel& panel() { static const Panel p; return p; }

// Named access to a set of values.
struct Reader {
    const Values& v;
    double num(const std::string& id) const { return v[size_t(panel().index.at(id))].x; }
    float pct(const char* id) const { return float(num(id) / 100); }
    int pick(const std::string& id) const {
        const int i = panel().index.at(id);
        return clampTo(v[size_t(i)].x, panel().list[size_t(i)].options.size());
    }
    bool on(const char* id) const { return num(id) > 0.5; }

    Place shown() const { return menus().read([&](const std::string& n) { return pick(n); }); }    // what the menus say
    // The depth is put to use, and the focus is a place in the monitor.
    bool picking() const {
        const int view = pick("view");
        const bool used = (on("useLens") && on("useBlur")) || on("showDepth") || view == VIEW_DEPTH || view == VIEW_MATTE;
        return used && pick("depthSource") == 0 && on("focusPick");
    }
    // Menus save a position, and positions move when lenses are added. While the
    // position is the one we noted, the noted lens is what the user chose.
    Place place() const {
        Place noted;
        return menus().find(lens(), noted) ? noted : shown();
    }
    int lens() const {                  // position in the library
        const Place p = shown();
        const int noted = lensOf(num("lensKey"));
        if (noted < 0) return menus().lens(p);
        const double place = num("lensPlace"), edition = num("lensEdition");
        if (place == codeOf(p)) return noted;
        // The menus were touched, or they are not the ones this was saved with.
        // Then the lens may not even be in them, while it waits for better data.
        const bool fresh = edition == 0 && place == panel().list[size_t(panel().index.at("lensPlace"))].def && num("lensKey") == panel().list[size_t(panel().index.at("lensKey"))].def;
        return edition != menus().edition() && !fresh ? noted : menus().lens(p);
    }
    int lights() const { return clampTo(num("lightCount"), kLights + 1); }
    int slots() const {                 // how many are shown: never fewer than are used
        int n = clampTo(num("filterCount"), kFilterSlots + 1);
        n = std::max(n, kFirstSlots);
        for (int k = 0; k < kFilterSlots; k++) if (filter(k)) n = std::max(n, k + 1);
        return n;
    }
    int filter(int slot) const {        // 0 is none
        const std::string id = filterMenu(slot);
        const int i = pick(id);
        if (i && num(id + "Place") == i)
            for (size_t k = 0; k < filterDb().filters().size(); k++)
                if (keyOf(filterDb().filters()[k].id) == num(id + "Key")) return int(k) + 1;
        return i;
    }
};

}  // namespace

void setFolder(const std::string& path) { gFolder = path; }
const std::vector<Control>& controls() { return panel().list; }
int indexOf(const std::string& id) {
    auto i = panel().index.find(id);
    return i == panel().index.end() ? -1 : i->second;
}

Values defaults() {
    Values v;
    for (auto& c : controls()) v.push_back({c.def, c.def});
    return v;
}

std::vector<int> changed(Values& v, int index) {
    const std::string id = controls()[size_t(index)].id;
    const Values before = v;
    const Reader r{v};
    auto set = [&](const std::string& n, double x) { v[size_t(indexOf(n))].x = x; };
    auto choose = [&](const Place& p) {
        menus().write(p, [&](const std::string& n, int x) { set(n, x); });
        menus().keepIris(lensOf(r.num("lensKey")), menus().lens(p), [&](const std::string& n) { return r.pick(n); },
                         [&](const std::string& n, int x) { set(n, x); });
        set("lensPlace", codeOf(p));
        set("lensKey", keyOf(db().lenses()[size_t(menus().lens(p))].id));
        set("lensEdition", menus().edition());
    };
    // stay as close to the focal length in use as the new lens allows
    auto keepFocal = [&](const Place& p) {
        const int was = lensOf(r.num("lensKey"));
        choose(menus().withFocal(p, was >= 0 ? db().lenses()[size_t(was)].mm : 0));
    };
    if (id == "next" || id == "previous") keepFocal(menus().step(r.place(), id == "next" ? 1 : -1));
    else if (menus().isFocal(id)) choose(r.shown());
    else if (menus().isMenu(id) && !menus().isIris(id)) keepFocal(r.shown());
    for (int k = 0; k < kFilterSlots; k++)
        if (id == filterMenu(k)) {
            const int i = r.pick(id);
            set(id + "Place", i);
            set(id + "Key", i ? keyOf(filterDb().filters()[size_t(i - 1)].id) : 0);
        }
    if (id == "addLight") set("lightCount", std::min(r.lights() + 1, kLights));
    if (id == "removeLight") set("lightCount", std::max(r.lights() - 1, 0));
    if (id == "addFilter") set("filterCount", std::min(r.slots() + 1, kFilterSlots));
    if (id == "removeFilter") {
        const int last = r.slots() - 1;
        if (last >= kFirstSlots) for (const char* part : {"", "Place", "Key"}) set(filterMenu(last) + part, 0);
        set("filterCount", std::max(last, kFirstSlots));
    }
    std::vector<int> out;
    for (size_t i = 0; i < v.size(); i++) if (v[i].x != before[i].x || v[i].y != before[i].y) out.push_back(int(i));
    return out;
}

std::vector<bool> visible(const Values& v) {
    const Reader r{v};
    std::vector<bool> show(v.size(), true);
    auto set = [&](const std::string& n, bool on) { show[size_t(indexOf(n))] = on; };
    const Place p = r.shown();
    const bool lens = r.on("useLens"), filters = r.on("useFilters");
    for (auto& m : menus().menus()) set(m.id, lens && menus().shown(m.id, p, r.lens()));
    for (const char* n : {"previous", "next", "strength", "skin", "useBlur"}) set(n, lens);
    set("blur", lens && r.on("useBlur"));
    for (size_t i = 0; i < show.size(); i++) if (controls()[i].type == HIDDEN || controls()[i].type == PROBE) show[i] = false;
    set("splitPos", r.pick("view") == VIEW_SPLIT);
    const bool depth = r.pick("depthSource") == 0, pick = r.on("focusPick"), blur = lens && r.on("useBlur");
    const int view = r.pick("view");
    // without blur or a look at the map, the depth does nothing
    const bool mapped = depth && (blur || r.on("showDepth") || view == VIEW_DEPTH || view == VIEW_MATTE);
    const Traits t = traitsOf(db().lenses()[size_t(r.lens())], menus().closed(r.lens(), [&](const std::string& n) { return r.pick(n); }), blur);
    set("showDepth", depth);
    set("focus", (mapped && !pick) || (!mapped && lens && t.breathe));
    set("focusPoint", mapped && pick);
    for (const char* n : {"focusPick", "focusRange", "depthNear", "depthFar", "depthBalance", "edgeClean"}) set(n, mapped);
    set("depthSmooth", mapped && r.pick("pictureQuality") != QUALITY_DRAFT);
    set("diopter", mapped && filters);
    for (auto& f : {std::make_pair("mSwirl", t.swirl), {"mBokeh", t.bokeh}, {"mSqueeze", t.oval}, {"mGlow", t.glow}, {"mVeil", t.veil},
                     {"mSoft", t.soft}, {"mCa", t.ca}, {"mDist", t.dist}, {"mVig", t.vig}, {"mColour", t.colour},
                    {"mBreathe", t.breathe && !(mapped && pick)}, {"centre", true}}) set(f.first, lens && f.second);
    bool lines = false, turns = false, grad = false;
    const int count = r.slots();
    set("filterArt", !order(v).empty());
    set("addFilter", filters && count < kFilterSlots);
    set("removeFilter", filters && count > kFirstSlots);
    for (int k = 0; k < kFilterSlots; k++) {
        const int f = filters ? r.filter(k) : 0;
        set(filterMenu(k), filters && k < count);
        set(filterMenu(k) + "Strength", f > 0);
        if (f) {
            lines = lines || filterDb().filters()[size_t(f - 1)].lines > 0;
            turns = turns || filterDb().filters()[size_t(f - 1)].lines > 1;
            grad = grad || filterDb().filters()[size_t(f - 1)].kind == "grad";
        }
    }
    set("starAngle", turns);
    set("starLength", lines);
    set("highlights", lens || lines);
    const bool some = lens && (t.streak || t.ghost), flares = some && r.on("useFlares"), manual = flares && r.pick("flareMode") != FLARES_AUTO;
    set("flareThreshold", lines || flares);
    set("useFlares", some);
    set("flareMode", flares);
    set("flareHue", flares);
    set("streakLength", flares && t.streak);
    set("mStreak", flares && t.streak);
    set("mGhost", flares && t.ghost);
    const int placed = manual ? r.lights() : 0;
    set("addLight", manual && placed < kLights);
    set("removeLight", placed > 0);
    for (int i = 0; i < kLights; i++) {
        for (const char* part : {"", "Kind", "Size", "Gain", "Warm"}) set(lightName(i, part), i < placed);
        set(lightName(i, "Reach"), i < placed && r.pick(lightName(i, "Kind")) == LIGHT_PICTURE);
        set(lightName(i, "Streak"), i < placed && t.streak);
        set(lightName(i, "Ghost"), i < placed && t.ghost);
    }
    for (const char* n : {"gradPos", "gradAngle", "gradSoft"}) set(n, grad);
    for (const char* n : {"diopterFocus", "diopterPos", "diopterAngle"}) set(n, mapped && filters && r.on("diopter"));
    return show;
}

std::vector<Placed> order(const Values& v) {
    const Reader r{v};
    std::vector<Placed> out;
    for (int k = 0; k < kFilterSlots && r.on("useFilters"); k++)
        if (const int f = r.filter(k)) out.push_back({k + 1, &filterDb().filters()[size_t(f - 1)]});
    return out;
}

Look look(const Values& v) {
    const Reader r{v};
    Look out;
    out.lens = &db().lenses()[size_t(r.lens())];
    Settings& s = out.settings;
    const bool filters = r.on("useFilters");
    s.strength = r.on("useLens") ? r.pct("strength") : 0;
    s.closed = menus().closed(r.lens(), [&](const std::string& n) { return r.pick(n); });
    s.transfer = r.pick("footage");
    s.view = r.on("showDepth") && r.pick("depthSource") == 0 ? int(VIEW_MATTE) : r.pick("view");
    s.splitPos = r.pct("splitPos");
    s.blur = r.on("useBlur") ? r.pct("blur") : 0;
    s.focus = r.pct("focus");
    s.focusRange = r.pct("focusRange") * 0.5f;
    s.focusPick = r.on("focusPick");
    const Value fp = v[size_t(indexOf("focusPoint"))], c = v[size_t(indexOf("centre"))];
    s.focusX = float(fp.x); s.focusY = float(fp.y);
    s.centreX = float(c.x - 0.5); s.centreY = float(c.y - 0.5);
    s.depthNear = r.pct("depthNear"); s.depthFar = r.pct("depthFar"); s.depthBalance = r.pct("depthBalance"); s.edgeClean = r.pct("edgeClean");
    s.highlights = r.pct("highlights"); s.flareThreshold = r.pct("flareThreshold"); s.skin = r.pct("skin");
    s.flareMode = r.pick("flareMode");
    s.streakLength = r.pct("streakLength"); s.flareHue = float(r.num("flareHue"));
    if (!r.on("useFlares")) s.flareMode = FLARES_AUTO;
    s.lightCount = s.flareMode == FLARES_AUTO ? 0 : r.lights();
    for (int i = 0; i < s.lightCount; i++) {
        Light& l = s.lights[i];
        auto part = [&](const char* n) { return float(r.num(lightName(i, n)) / 100); };
        const Value at = v[size_t(indexOf(lightName(i)))];
        l.x = float(at.x); l.y = float(at.y);
        l.kind = r.pick(lightName(i, "Kind"));
        l.reach = part("Reach") * part("Reach");            // finer steps where it is small
        l.size = part("Size"); l.gain = part("Gain"); l.warm = part("Warm"); l.streak = part("Streak"); l.ghost = part("Ghost");
    }
    s.mSwirl = r.pct("mSwirl"); s.mBokeh = r.pct("mBokeh"); s.mSqueeze = r.pct("mSqueeze");
    s.mGlow = r.pct("mGlow"); s.mVeil = r.pct("mVeil"); s.mStreak = r.on("useFlares") ? r.pct("mStreak") : 0; s.mGhost = r.on("useFlares") ? r.pct("mGhost") : 0;
    s.mSoft = r.pct("mSoft"); s.mCa = r.pct("mCa"); s.mDist = r.pct("mDist"); s.mVig = r.pct("mVig");
    s.mColour = r.pct("mColour"); s.mBreathe = r.picking() ? 0 : r.pct("mBreathe");      // it follows Focus Distance
    for (int i = 0; i < kFilterSlots && filters; i++)
        if (const int f = r.filter(i)) {
            s.filters[i].filter = &filterDb().filters()[size_t(f - 1)];
            s.filters[i].strength = kFilterStrengths[r.pick(filterMenu(i) + "Strength")];
        }
    s.starAngle = float(r.num("starAngle")); s.starLength = r.pct("starLength");
    s.gradPos = r.pct("gradPos"); s.gradAngle = float(r.num("gradAngle")); s.gradSoft = r.pct("gradSoft");
    s.diopter = filters && r.on("diopter");
    s.diopterPos = r.pct("diopterPos"); s.diopterAngle = float(r.num("diopterAngle")); s.diopterFocus = r.pct("diopterFocus");
    s.rmDist = r.pct("rmDist"); s.rmVig = r.pct("rmVig"); s.rmCa = r.pct("rmCa");
    s.draft = r.pick("pictureQuality") == QUALITY_DRAFT;     // never the host's idea of a preview, which could be an export
    s.best = !s.draft;
    const bool blurs = s.blur > 0 && s.strength > 0 && out.lens->size > 0;
    out.depth = r.pick("depthSource") == 0 && (blurs || s.view == VIEW_DEPTH || s.view == VIEW_MATTE);
    out.smoothing = out.depth && s.blur > 0 && !s.draft ? r.pct("depthSmooth") : 0;
    return out;
}

}  // namespace panel
