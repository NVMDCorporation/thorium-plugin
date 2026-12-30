#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <tuple>

#include "ofxsImageEffect.h"
#include "ofxDrawSuite.h"

#include "depth.h"
#include "dynlib.h"
#include "engine.h"
#include "filterart.h"
#include "lensmenu.h"
#include "log.h"
#include "product.h"
#include "track.h"

extern const char* const kLensData;
extern const char* const kFilterData;

namespace {

enum DepthSource { DEPTH_BUILTIN, DEPTH_INPUT, DEPTH_OFF };
const float kFilterStrengths[] = {0.18f, 0.35f, 0.6f, 1.0f, 1.7f};      // 1/8, 1/4, 1/2, 1, 2
// Only the user decides. Resolve does not say whether it plays or exports, so anything
// automatic could end up in an export. Projects from when it was "quality" open as Best.

std::string resourceFolder() {
    std::string p;
#ifdef _WIN32
    HMODULE m = nullptr;
    char buf[MAX_PATH] = {};
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<const char*>(&resourceFolder), &m);
    GetModuleFileNameA(m, buf, MAX_PATH);
    p = buf;
    std::replace(p.begin(), p.end(), '\\', '/');
#else
    Dl_info info;
    if (dladdr(reinterpret_cast<void*>(&resourceFolder), &info) && info.dli_fname) p = info.dli_fname;
#endif
    size_t a = p.rfind('/');                                   // .../Contents/<arch>/x.ofx
    size_t b = a == std::string::npos || a == 0 ? a : p.rfind('/', a - 1);
    return b == std::string::npos ? "." : p.substr(0, b) + "/Resources";
}

// Lenses come from the text file in the bundle, so new ones can be added
// without a new build. The copy inside the plugin is the fallback.
template <class Db> Db loadLibrary(const char* file, const char* builtIn) {
    Db x;
    std::ifstream f(resourceFolder() + "/" + file);
    std::stringstream s;
    s << f.rdbuf();
    if (!f || !x.parse(s.str())) x.parse(builtIn);
    return x;
}
const LensDb& db() { static const LensDb d = loadLibrary<LensDb>("lenses.txt", kLensData); return d; }
const FilterDb& filterDb() { static const FilterDb d = loadLibrary<FilterDb>("filters.txt", kFilterData); return d; }

std::string lightName(int i, const char* part = "") { return "light" + std::to_string(i + 1) + part; }
std::string filterMenu(int slot) { return "filter" + std::to_string(slot + 1); }
const char* const kFirstLens = "helios44";

const LensMenus& menus() { static const LensMenus m(db(), kFirstLens); return m; }

Workspace& workspaceFor(const std::shared_ptr<Backend>& b) {
    static std::mutex m;
    static auto& all = *new std::map<Backend*, std::unique_ptr<Workspace>>;
    std::lock_guard<std::mutex> g(m);
    auto& w = all[b.get()];
    if (!w) w = std::make_unique<Workspace>(b);
    return *w;
}

// Every control that holds a value or can be pressed, filled in by the description.
std::set<std::string>& paramNames() { static std::set<std::string> n; return n; }

class LensPlugin : public OFX::ImageEffect {
public:
    explicit LensPlugin(OfxImageEffectHandle h) : ImageEffect(h) {
        src_ = fetchClip(kOfxImageEffectSimpleSourceClipName);
        dst_ = fetchClip(kOfxImageEffectOutputClipName);
        depthIn_ = fetchClip("Depth");
        depthSource_ = fetchChoiceParam("depthSource");
        note_ = fetchStringParam("depthNote");
        focusPick_ = fetchBooleanParam("focusPick");
        // The OFX library remembers every control in a plain map. Fill it now, on
        // one thread, because a host may render the first frames on several.
        for (auto& n : paramNames()) getParam(n);
        restoreLens();
        for (int m = 0; m < kFilterSlots; m++) restore(m);
        refresh();
    }

    void render(const OFX::RenderArguments& a) override;
    bool isIdentity(const OFX::IsIdentityArguments& a, OFX::Clip*& clip, double& t) override {
        if (!isUntouched(settings(a.time))) return false;
        clip = src_;
        t = a.time;
        return true;
    }
    void getRegionsOfInterest(const OFX::RegionsOfInterestArguments& a, OFX::RegionOfInterestSetter& r) override {
        // flares and distortion can reach anywhere
        r.setRegionOfInterest(*src_, src_->getRegionOfDefinition(a.time));
        if (depthIn_->isConnected()) r.setRegionOfInterest(*depthIn_, depthIn_->getRegionOfDefinition(a.time));
    }
    void getFramesNeeded(const OFX::FramesNeededArguments& a, OFX::FramesNeededSetter& f) override {
        OfxRangeD r{a.time - (smoothing(a.time) > 0 ? 2 : 0), a.time};
        const OfxRangeD clip = src_->getFrameRange();
        if (clip.min <= a.time) r.min = std::max(r.min, clip.min);
        f.setFramesNeeded(*src_, r);
    }
    void changedParam(const OFX::InstanceChangedArgs& a, const std::string& name) override {
        if (a.reason == OFX::eChangePluginEdit) return;          // our own changes are already complete
        if (name == "next" || name == "previous") {
            choose(menus().withFocal(menus().step(place(), name == "next" ? 1 : -1), lastFocal()));
        } else if (menus().isFocal(name)) {
            rememberLens();
        } else if (menus().isMenu(name) && !menus().isIris(name)) {
            choose(menus().withFocal(place(), lastFocal()));          // stay close to the focal length in use
        }
        for (int m = 0; m < kFilterSlots; m++)
            if (name == filterMenu(m)) remember(m);
        if (menus().isMenu(name)) refresh();
        if (name == "addLight") setLights(lights() + 1);
        if (name == "removeLight") setLights(lights() - 1);
        if (name == "addFilter") setSlots(slots() + 1);
        if (name == "removeFilter" && slots() > kFirstSlots) {
            const int last = slots() - 1;
            fetchChoiceParam(filterMenu(last))->setValue(0);
            remember(last);
            setSlots(last);
        }
        if (name.rfind("filter", 0) == 0 || name.rfind("use", 0) == 0 || name == "addFilter" || name == "removeFilter") refresh();
        for (const char* n : {"next", "previous", "view", "depthSource", "focusPick", "showDepth", "diopter", "pictureQuality", "flareMode", "addLight", "removeLight"})
            if (name == n) refresh();
        for (int i = 0; i < kLights; i++) {
            if (name == lightName(i, "Kind")) refresh();
            if (name == lightName(i, "Track")) track(i, a.time);
        }
    }
    void changedClip(const OFX::InstanceChangedArgs&, const std::string&) override { refresh(); }

    // The filters in use, front one first.
    std::vector<Placed> order() {
        std::vector<Placed> v;
        bool on;
        fetchBooleanParam("useFilters")->getValue(on);
        for (int k = 0; k < kFilterSlots && on; k++) if (const Filter* f = filter(k)) v.push_back({k + 1, f});
        return v;
    }
    std::vector<Placed> orderShown() {
        bool on;
        fetchBooleanParam("showOrder")->getValue(on);
        return on ? order() : std::vector<Placed>();
    }
    // Lights to flare that the user places: how many are in use.
    int lights() {
        std::string s;
        fetchStringParam("lightCount")->getValue(s);
        return std::min(std::max(s.empty() ? 1 : std::atoi(s.c_str()), 0), kLights);
    }
    int lightsShown(double t) { return flag("useLens", t) && flag("useFlares", t) && choice("flareMode", t) != FLARES_AUTO && flares_ ? lights() : 0; }
    // The depth is put to use, and the focus is a place in the viewer.
    bool picking(double t) {
        const int v = choice("view", t);
        const bool used = (flag("useLens", t) && flag("useBlur", t)) || flag("showDepth", t) || v == VIEW_DEPTH || v == VIEW_MATTE;
        return used && choice("depthSource", t) != DEPTH_OFF && flag("focusPick", t);
    }

private:
    float value(const char* n, double t) { return float(fetchDoubleParam(n)->getValueAtTime(t)); }
    int choice(const char* n, double t) { int v; fetchChoiceParam(n)->getValueAtTime(t, v); return v; }
    bool flag(const char* n, double t) { return fetchBooleanParam(n)->getValueAtTime(t); }

    float smoothing(double t) {
        return choice("depthSource", t) == DEPTH_BUILTIN && choice("pictureQuality", t) != QUALITY_DRAFT && flag("useBlur", t) && value("blur", t) > 0 ? value("depthSmooth", t) / 100 : 0;
    }

    // The menu position is what hosts save, but positions shift when lenses or
    // filters are added. Next to it we keep "position:id" and trust the id.
    static int size(int) { return int(filterDb().filters().size()) + 1; }
    // The first entry is "None", which has an empty id.
    static std::string idAt(int, int i) { return i ? filterDb().filters()[size_t(i - 1)].id : ""; }

    void remember(int m) {
        int i;
        fetchChoiceParam(filterMenu(m))->getValue(i);
        if (i >= 0 && i < size(m)) fetchStringParam(filterMenu(m) + "Id")->setValue(std::to_string(i) + ":" + idAt(m, i));
    }
    // The menu entry that was really meant.
    int selected(int m) {
        int i;
        std::string s;
        fetchChoiceParam(filterMenu(m))->getValue(i);
        fetchStringParam(filterMenu(m) + "Id")->getValue(s);
        size_t c = s.find(':');
        if (c != std::string::npos && s.substr(0, c) == std::to_string(i))
            for (int k = 0; k < size(m); k++)
                if (idAt(m, k) == s.substr(c + 1)) return k;
        return std::min(std::max(i, 0), size(m) - 1);
    }
    void restore(int m) {
        int i, j = selected(m);
        fetchChoiceParam(filterMenu(m))->getValue(i);
        if (i != j) {
            fetchChoiceParam(filterMenu(m))->setValue(j);
            remember(m);
        }
    }
    // How many filter slots the panel shows: those asked for, and never fewer than are used.
    int slots() {
        std::string s;
        fetchStringParam("filterCount")->getValue(s);
        int n = std::max(kFirstSlots, std::atoi(s.c_str()));
        for (int k = 0; k < kFilterSlots; k++) if (selected(k)) n = std::max(n, k + 1);
        return std::min(n, kFilterSlots);
    }
    void setSlots(int n) { fetchStringParam("filterCount")->setValue(std::to_string(std::min(std::max(n, kFirstSlots), kFilterSlots))); }
    void setLights(int n) { fetchStringParam("lightCount")->setValue(std::to_string(std::min(std::max(n, 0), kLights))); }
    const Filter* filter(int slot) {
        int f = selected(slot);
        return f ? &filterDb().filters()[size_t(f - 1)] : nullptr;
    }

    // The same idea for the lens, whose place is four menus: "type,maker,set,focal#edition:id".
    using Place = LensMenus::Place;
    int menuValue(const std::string& n) { int v; fetchChoiceParam(n)->getValue(v); return v; }
    Place place() { return menus().read([&](const std::string& n) { return menuValue(n); }); }
    static std::string placeText(const Place& p) {
        return std::to_string(p.type) + "," + std::to_string(p.maker) + "," + std::to_string(p.set) + "," + std::to_string(p.focal) + "#" + std::to_string(menus().edition());
    }
    std::string lensNote() { std::string s; fetchStringParam("lensId")->getValue(s); return s; }
    // Position in the library of the lens that was really meant.
    int lensIndex() {
        const std::string s = lensNote();
        const Place p = place();
        const size_t c = s.find(':');
        const int i = c == std::string::npos ? -1 : db().indexOf(s.substr(c + 1));
        if (i < 0) return menus().lens(p);
        const std::string where = s.substr(0, c);
        if (where == placeText(p)) return i;             // nobody touched the menus since
        // The menus were touched, or they are not the ones this was saved with.
        // Then the lens may not even be in them, while it waits for better data.
        const size_t e = where.rfind('#');
        return e == std::string::npos || where.substr(e + 1) != std::to_string(menus().edition()) ? i : menus().lens(p);
    }
    const Lens& lens() { return db().lenses()[size_t(lensIndex())]; }
    void rememberLens() {
        const Place p = place();
        const std::string s = lensNote();
        menus().keepIris(db().indexOf(s.empty() ? kFirstLens : s.substr(s.find(':') + 1)), menus().lens(p), [&](const std::string& n) { return menuValue(n); },
                         [&](const std::string& n, int v) { fetchChoiceParam(n)->setValue(v); });
        fetchStringParam("lensId")->setValue(placeText(p) + ":" + db().lenses()[size_t(menus().lens(p))].id);
    }
    void choose(const Place& p) {
        menus().write(p, [&](const std::string& n, int v) { fetchChoiceParam(n)->setValue(v); });
        rememberLens();
    }
    void restoreLens() {
        const Place p = place();
        Place want;
        const int i = lensIndex();
        bool same = i == menus().lens(p);
        menus().write(p, [&](const std::string& n, int v) { same = same && menuValue(n) == v; });
        if (!same && menus().find(i, want)) choose(want);
    }
    // The focal length in use before the menus changed.
    float lastFocal() {
        const std::string s = lensNote();
        const int i = db().indexOf(s.empty() ? kFirstLens : s.substr(s.find(':') + 1));
        return i >= 0 ? db().lenses()[size_t(i)].mm : 0;
    }
    // Controls that would do nothing right now are hidden, or greyed out in
    // hosts that cannot hide them.
    void show(const std::string& n, bool on) {
        OFX::Param* p = getParam(n);
        // hosts redraw the panel on every change, so leave alone what is right already
        auto old = shown_.find(n);
        if (old != shown_.end() && old->second == on) return;
        shown_[n] = on;
        p->setIsSecret(!on);
        p->setEnabled(on);
    }
    void refresh() {
        int s;
        depthSource_->getValue(s);
        std::string msg = "Off: only the frame edges blur";
        if (s == DEPTH_INPUT) msg = depthIn_->isConnected() ? "Using the connected depth map" : "Connect a depth map to the second input";
        if (s == DEPTH_BUILTIN) {
            // opening the estimator takes seconds, too long for the host's window to wait
            depth::prepare();
            std::string why = depth::knownProblem();
            msg = why.empty() ? "Built-in" : "Not available: " + why;
        }
        std::string old;
        note_->getValue(old);
        if (msg != old) note_->setValue(msg);
        bool pick;
        focusPick_->getValue(pick);
        auto used = [&](const char* n) { bool v; fetchBooleanParam(n)->getValue(v); return v; };
        const bool lens = used("useLens"), blur = lens && used("useBlur"), filters = used("useFilters");
        const bool on = s != DEPTH_OFF;
        int view;
        fetchChoiceParam("view")->getValue(view);
        bool diopter;
        fetchBooleanParam("diopter")->getValue(diopter);
        bool lines = false, turns = false, grad = false;
        for (int k = 0; k < kFilterSlots && filters; k++)
            if (const Filter* f = filter(k)) {
                lines = lines || f->lines > 0;
                turns = turns || f->lines > 1;
                grad = grad || f->kind == "grad";
            }
        const Place p = place();
        const int now = lensIndex();
        for (auto& m : menus().menus()) show(m.id, lens && menus().shown(m.id, p, now));
        for (const char* n : {"previous", "next", "strength", "skin", "useBlur"}) show(n, lens);
        show("blur", blur);
        show("splitPos", view == VIEW_SPLIT);
        // without blur or a look at the map, the depth does nothing
        const bool mapped = on && (blur || used("showDepth") || view == VIEW_DEPTH || view == VIEW_MATTE);
        const Traits t = traitsOf(db().lenses()[size_t(now)], menus().closed(now, [&](const std::string& n) { return menuValue(n); }), blur);
        show("showDepth", on);
        show("focus", (mapped && !pick) || (!mapped && lens && t.breathe));
        show("focusPoint", mapped && pick);
        for (const char* n : {"focusPick", "focusRange", "depthNear", "depthFar", "depthBalance", "edgeClean"}) show(n, mapped);
        show("diopter", mapped && filters);
        show("depthSmooth", mapped && s == DEPTH_BUILTIN && menuValue("pictureQuality") != QUALITY_DRAFT);
        show("depthInvert", mapped && s == DEPTH_INPUT);
        for (auto& f : {std::make_pair("mSwirl", t.swirl), {"mBokeh", t.bokeh}, {"mSqueeze", t.oval}, {"mGlow", t.glow}, {"mVeil", t.veil},
                         {"mSoft", t.soft}, {"mCa", t.ca}, {"mDist", t.dist}, {"mVig", t.vig}, {"mColour", t.colour},
                        {"mBreathe", t.breathe && !(mapped && pick)}, {"centre", true}}) show(f.first, lens && f.second);
        show("highlights", lens || lines);
        flares_ = t.streak || t.ghost;
        const bool some = lens && flares_, flares = some && used("useFlares"), manual = flares && menuValue("flareMode") != FLARES_AUTO;
        show("flareThreshold", lines || flares);
        show("useFlares", some);
        show("flareMode", flares);
        show("flareHue", flares);
        show("streakLength", flares && t.streak);
        show("mStreak", flares && t.streak);
        show("mGhost", flares && t.ghost);
        const int placed = manual ? lights() : 0;
        show("addLight", manual && placed < kLights);
        show("removeLight", placed > 0);
        show("trackNote", placed > 0);
        for (int i = 0; i < kLights; i++)
            for (const char* part : {"", "Kind", "Size", "Reach", "Track", "Gain", "Warm", "Streak", "Ghost"})
                show(lightName(i, part), i < placed && ((std::strcmp(part, "Reach") && std::strcmp(part, "Track")) || menuValue(lightName(i, "Kind")) == LIGHT_PICTURE) && (std::strcmp(part, "Streak") || t.streak) && (std::strcmp(part, "Ghost") || t.ghost));
        const int count = slots();
        const std::vector<Placed> stack = order();
        const std::string words = filterOrder(stack);
        fetchStringParam("filterOrder")->getValue(old);
        if (words != old) fetchStringParam("filterOrder")->setValue(words);
        show("filterOrder", !stack.empty());
        show("showOrder", !stack.empty());
        show("addFilter", filters && count < kFilterSlots);
        show("removeFilter", filters && count > kFirstSlots);
        for (int k = 0; k < kFilterSlots; k++) {
            show(filterMenu(k), filters && k < count);
            show(filterMenu(k) + "Strength", filters && filter(k));
        }
        show("starAngle", turns);
        show("starLength", lines);
        for (const char* n : {"gradPos", "gradAngle", "gradSoft"}) show(n, grad);
        for (const char* n : {"diopterFocus", "diopterPos", "diopterAngle"}) show(n, mapped && filters && diopter);
    }

    Settings settings(double t);
    void track(int light, double from);
    void draw(const OFX::RenderArguments& a);
    // Resolve has no such messages, and asking for one anyway fails the frame.
    void say(const std::string& problem) {
        if (!problem.empty()) logLine(problem);
        if (!OFX::getImageEffectHostDescription()->supportsMessageSuiteV2) return;
        try {
            if (problem.empty()) clearPersistentMessage();
            else setPersistentMessage(OFX::Message::eMessageError, "", problem);
        } catch (const std::exception&) {
        }
    }
    OFX::Clip *src_, *dst_, *depthIn_;
    std::map<std::string, bool> shown_;
    std::atomic<bool> flares_{false};                       // this lens has some
    OFX::ChoiceParam* depthSource_;
    OFX::StringParam* note_;
    OFX::BooleanParam* focusPick_;
};

Settings LensPlugin::settings(double t) {
    Settings s;
    auto pct = [&](const char* n) { return value(n, t) / 100.0f; };
    const bool filters = flag("useFilters", t);
    s.strength = flag("useLens", t) ? pct("strength") : 0;
    s.closed = menus().closed(lensIndex(), [&](const std::string& n) { return choice(n.c_str(), t); });
    s.transfer = choice("footage", t);
    s.view = flag("showDepth", t) && choice("depthSource", t) != DEPTH_OFF ? int(VIEW_MATTE) : choice("view", t);
    s.splitPos = pct("splitPos");
    s.blur = flag("useBlur", t) ? pct("blur") : 0;
    s.focus = pct("focus");
    s.focusRange = pct("focusRange") * 0.5f;
    s.focusPick = flag("focusPick", t);
    OfxPointD fp, c;
    fetchDouble2DParam("focusPoint")->getValueAtTime(t, fp.x, fp.y);
    s.focusX = float(fp.x); s.focusY = float(fp.y);
    s.depthInvert = flag("depthInvert", t);
    s.depthNear = pct("depthNear"); s.depthFar = pct("depthFar"); s.depthBalance = pct("depthBalance");
    s.edgeClean = pct("edgeClean");
    s.highlights = pct("highlights");
    s.flareThreshold = pct("flareThreshold");
    s.skin = pct("skin");
    s.flareMode = choice("flareMode", t);
    s.streakLength = pct("streakLength"); s.flareHue = value("flareHue", t);
    const bool flares = flag("useFlares", t);
    if (!flares) s.flareMode = FLARES_AUTO;
    s.lightCount = s.flareMode == FLARES_AUTO ? 0 : lights();
    for (int i = 0; i < s.lightCount; i++) {
        Light& l = s.lights[i];
        auto part = [&](const char* n) { return value(lightName(i, n).c_str(), t) / 100; };
        OfxPointD at;
        fetchDouble2DParam(lightName(i))->getValueAtTime(t, at.x, at.y);
        l.x = float(at.x); l.y = float(at.y);
        l.kind = choice(lightName(i, "Kind").c_str(), t);
        l.reach = part("Reach") * part("Reach");            // finer steps where it is small
        l.size = part("Size"); l.gain = part("Gain"); l.warm = part("Warm"); l.streak = part("Streak"); l.ghost = part("Ghost");
    }
    fetchDouble2DParam("centre")->getValueAtTime(t, c.x, c.y);
    s.centreX = float(c.x); s.centreY = float(c.y);
    s.mSwirl = pct("mSwirl"); s.mBokeh = pct("mBokeh"); s.mSqueeze = pct("mSqueeze");
    s.mGlow = pct("mGlow"); s.mVeil = pct("mVeil"); s.mStreak = flares ? pct("mStreak") : 0; s.mGhost = flares ? pct("mGhost") : 0;
    s.mSoft = pct("mSoft"); s.mCa = pct("mCa"); s.mDist = pct("mDist"); s.mVig = pct("mVig");
    s.mColour = pct("mColour"); s.mBreathe = picking(t) ? 0 : pct("mBreathe");       // it follows Focus Distance
    for (int i = 0; i < kFilterSlots && filters; i++) {
        s.filters[i].filter = filter(i);
        if (!s.filters[i].filter) continue;
        s.filters[i].strength = kFilterStrengths[std::min(std::max(choice((filterMenu(i) + "Strength").c_str(), t), 0), 4)];
    }
    s.starAngle = value("starAngle", t); s.starLength = pct("starLength");
    s.gradPos = pct("gradPos"); s.gradAngle = value("gradAngle", t); s.gradSoft = pct("gradSoft");
    s.diopter = filters && flag("diopter", t);
    s.diopterPos = pct("diopterPos"); s.diopterAngle = value("diopterAngle", t); s.diopterFocus = pct("diopterFocus");
    s.rmDist = pct("rmDist"); s.rmVig = pct("rmVig"); s.rmCa = pct("rmCa");
    return s;
}

// Where renders found the lights, for the crosshairs in the viewer. Hosts may render in
// another copy of the effect, so they are told apart by what was asked: this place at this time.
class SeenLights {
public:
    void add(const Light& l, double t, const Found& f) {
        std::lock_guard<std::mutex> g(lock_);
        if (all_.size() > 20000) all_.clear();
        all_[key(l, t)] = f;
    }
    bool find(const Light& l, double t, Found& f) {
        std::lock_guard<std::mutex> g(lock_);
        const auto i = all_.find(key(l, t));
        if (i == all_.end()) return false;
        f = i->second;
        return true;
    }

private:
    using Key = std::tuple<float, float, float, double>;
    static Key key(const Light& l, double t) { return Key(l.x, l.y, l.reach, t); }
    std::mutex lock_;
    std::map<Key, Found> all_;
};
SeenLights& seenLights() { static SeenLights s; return s; }

// A host picture as the engine wants it. Pictures in main memory with unusual
// row layouts are copied into plain rows.
struct Bound {
    Image img;
    std::vector<float> copy;
};

Bound bindInput(OFX::Image& im, int w, int h, bool gpu) {
    Bound b;
    int rb = im.getRowBytes();
    if (gpu) {
        if (rb <= 0 || rb % 16) throw GpuError("unexpected picture layout");
        b.img = {im.getPixelData(), rb / 16};
        return b;
    }
    const char* p = static_cast<const char*>(im.getPixelData());
    if (rb % 16 == 0) {
        b.img = {const_cast<char*>(p), rb / 16};
        return b;
    }
    b.copy.resize(size_t(w) * h * 4);
    for (int y = 0; y < h; y++) std::memcpy(&b.copy[size_t(y) * w * 4], p + ptrdiff_t(y) * rb, size_t(w) * 16);
    b.img = {b.copy.data(), w};
    return b;
}

// Follows a light through the whole clip and leaves keyframes. Runs while the user waits.
void LensPlugin::track(int light, double from) {
    const std::string name = "Light " + std::to_string(light + 1);
    OFX::Double2DParam* point = fetchDouble2DParam(lightName(light));
    std::string problem;
    std::vector<TrackPoint> path;
    int hidden = 0, looked = 0;
    const auto began = std::chrono::steady_clock::now();
    auto late = [&] { return std::chrono::steady_clock::now() - began > std::chrono::minutes(3); };
    OfxPointD start;
    point->getValueAtTime(from, start.x, start.y);
    const float reach = std::max(settings(from).lights[light].reach, 0.02f);
    const Lens& glass = lens();
    const OfxRangeD clip = src_->getFrameRange();
    bool stopped = false, bars = false;
    try { progressStart("Following " + name); bars = true; } catch (const std::exception&) {}
    auto look = [&](LightTracker& follow, double t, Found& f) {
        std::unique_ptr<OFX::Image> im;
        try { im.reset(src_->fetchImage(t)); } catch (const std::exception& e) { problem = e.what(); }
        if (!im || !im->getPixelData()) { if (problem.empty()) problem = "no picture"; return false; }
        const OfxRectI b = im->getBounds();
        const int w = b.x2 - b.x1, h = b.y2 - b.y1;
        if (im->getPixelDepth() != OFX::eBitDepthFloat || im->getPixelComponents() != OFX::ePixelComponentRGBA || w <= 0 || h <= 0) { problem = "an unexpected kind of picture"; return false; }
        const Bound in = bindInput(*im, w, h, false);
        f = follow.next(glass, settings(t), w, h, static_cast<const float*>(in.img.buf), in.img.stride);
        looked++;
        return true;
    };
    for (int way : {1, -1}) {
        LightTracker follow(float(start.x), float(start.y), reach);
        std::vector<TrackPoint> leg;
        const double end = way > 0 ? clip.max : clip.min, span = std::max(clip.max - clip.min, 1.0);
        for (double t = from; way > 0 ? t <= end : t >= end; t += way) {
            Found f;
            if (stopped || late() || !look(follow, t, f)) break;
            if (t == from && f.sure <= 0) { problem = "no light under the crosshair"; break; }
            leg.push_back({t, f.x, f.y, f.sure >= 1});
            hidden += f.sure <= 0;
            if (follow.gone()) break;
            if (bars && !progressUpdate(std::min((way > 0 ? t - from : clip.max - t) / span, 1.0))) stopped = true;
        }
        if (way > 0) path = leg;
        else if (leg.size() > 1) path.insert(path.begin(), leg.rbegin(), leg.rend() - 1);
        if (path.empty()) break;
    }
    if (bars) try { progressEnd(); } catch (const std::exception&) {}
    const std::vector<TrackPoint> keys = fewer(path);
    std::string note;
    if (keys.empty()) note = name + ": " + (problem == "no light under the crosshair" ? problem : "this host gives no frames for tracking (" + problem + ")");
    else {
        beginEditBlock("Track " + name);
        for (unsigned n = point->getNumKeys(); n-- > 0;) {        // old keys on the way would pull it aside
            const double t = point->getKeyTime(int(n));
            if (t >= path.front().t && t <= path.back().t) point->deleteKeyAtTime(t);
        }
        for (auto& k : keys) point->setValueAtTime(k.t, k.x, k.y);
        fetchDoubleParam(lightName(light, "Reach"))->setValue(std::min(double(value(lightName(light, "Reach").c_str(), from)), 20.0));      // it is close now, so look no further
        endEditBlock();
        note = name + ": " + std::to_string(path.size()) + " frames, " + std::to_string(keys.size()) + " keyframes";
        if (hidden) note += ", covered in " + std::to_string(hidden);
        if (stopped) note += ", stopped";
        else if (late()) note += ", took too long: go to its end and press Track again";
    }
    fetchStringParam("trackNote")->setValue(note);
    logLine("Tracker, " + note + ", clip " + std::to_string(clip.min) + " to " + std::to_string(clip.max) + ", looked at " + std::to_string(looked) + (problem.empty() ? "" : ", last problem: " + problem));
}

void LensPlugin::render(const OFX::RenderArguments& a) {
    try {
        draw(a);
    } catch (const std::bad_alloc&) {
        say("Out of memory");
        OFX::throwSuiteStatusException(kOfxStatErrMemory);
    } catch (const OFX::Exception::Suite& e) {
        logLine(std::string("The host refused a request: ") + e.what());
        throw;
    } catch (const std::exception& e) {
        say(e.what());
        OFX::throwSuiteStatusException(kOfxStatFailed);
    }
    say("");
}

void LensPlugin::draw(const OFX::RenderArguments& a) {
    std::unique_ptr<OFX::Image> dst(dst_->fetchImage(a.time)), src(src_->fetchImage(a.time));
    if (!dst || !src) OFX::throwSuiteStatusException(kOfxStatFailed);
    if (dst->getPixelDepth() != OFX::eBitDepthFloat || dst->getPixelComponents() != OFX::ePixelComponentRGBA ||
        src->getPixelDepth() != OFX::eBitDepthFloat || src->getPixelComponents() != OFX::ePixelComponentRGBA)
        OFX::throwSuiteStatusException(kOfxStatErrImageFormat);
    const OfxRectI b = dst->getBounds(), sb = src->getBounds();
    const int w = b.x2 - b.x1, h = b.y2 - b.y1;
    if (w <= 0 || h <= 0) return;
    if (sb.x2 - sb.x1 != w || sb.y2 - sb.y1 != h) throw std::runtime_error("The input and output sizes differ");
    if (!dst->getPixelData() || !src->getPixelData()) throw std::runtime_error("The host gave an empty picture");

    std::shared_ptr<Backend> be;
    bool gpu = true;
    if (a.isEnabledMetalRender) be = metalBackend(a.pMetalCmdQ);
    else if (a.isEnabledCudaRender) be = cudaBackend(a.pCudaStream);
    else if (a.isEnabledOpenCLRender) be = openclBackend(a.pOpenCLCmdQ);
    else {
        static const std::shared_ptr<Backend> cpu = makeCpuBackend();
        be = cpu;
        gpu = false;
    }
    Settings s = settings(a.time);
    s.draft = choice("pictureQuality", a.time) == QUALITY_DRAFT;
    s.best = !s.draft;
    const Lens lens = this->lens();
    Bound in = bindInput(*src, w, h, gpu);

    // the output may need the same treatment on the way back
    const int drb = dst->getRowBytes();
    const bool plain = gpu || drb % 16 == 0;
    if (gpu && (drb <= 0 || drb % 16)) throw GpuError("unexpected picture layout");
    std::vector<float> tmp(plain ? 0 : size_t(w) * h * 4);
    Image out = plain ? Image{dst->getPixelData(), drb / 16} : Image{tmp.data(), w};

    Workspace& ws = workspaceFor(be);
    std::lock_guard<std::mutex> g(ws.lock);

    DepthMap map;
    std::unique_ptr<OFX::Image> depthImage;
    Bound depthBound;
    const int source = choice("depthSource", a.time);
    const bool wanted = (s.blur > 0 && s.strength > 0 && lens.size > 0) || s.view == VIEW_DEPTH || s.view == VIEW_MATTE;
    if (wanted && source == DEPTH_INPUT && depthIn_->isConnected()) {
        depthImage.reset(depthIn_->fetchImage(a.time));
        if (depthImage && depthImage->getPixelDepth() == OFX::eBitDepthFloat &&
            depthImage->getPixelComponents() == OFX::ePixelComponentRGBA) {
            const OfxRectI d = depthImage->getBounds();
            map.w = d.x2 - d.x1; map.h = d.y2 - d.y1;
            if (map.w > 0 && map.h > 0) {
                depthBound = bindInput(*depthImage, map.w, map.h, gpu);
                map.buf = depthBound.img.buf;
                map.stride = depthBound.img.stride;
            }
        }
    } else if (wanted && source == DEPTH_BUILTIN && depth::problem().empty()) {
        try {
            int dw, dh;
            depth::inputSize(w, h, s.draft, dw, dh);
            auto estimate = [&](Image im) {
                std::vector<float> small;
                shrinkForDepth(ws, s, w, h, im, dw, dh, 1.0f, small);
                return depth::estimate(small, dw, dh, s.draft, this, a.time);
            };
            depth::MapPtr now = s.draft ? depth::again(this, a.time, dw, dh) : nullptr;
            if (!now) now = estimate(in.img);
            std::vector<depth::MapPtr> before;
            const float smooth = s.draft ? 0 : smoothing(a.time);
            for (int k = 1; k <= 2 && smooth > 0; k++) {
                std::unique_ptr<OFX::Image> p;
                try {
                    p.reset(src_->fetchImage(a.time - k));
                } catch (const std::exception&) {           // a host that cannot give earlier frames
                }
                if (!p || !p->getPixelData()) break;        // start of the clip
                const OfxRectI pb = p->getBounds();
                if (pb.x2 - pb.x1 != w || pb.y2 - pb.y1 != h || p->getPixelDepth() != OFX::eBitDepthFloat ||
                    p->getPixelComponents() != OFX::ePixelComponentRGBA) break;
                Bound pi = bindInput(*p, w, h, gpu);
                before.push_back(estimate(pi.img));
            }
            std::vector<float> z = depth::stabilise(now, before, smooth);
            map.w = map.stride = now->w;
            map.h = now->h;
            map.buf = ws.get(S_DEPTH, z.size() * 4);
            be->upload(map.buf, z.data(), z.size() * 4);
            s.depthInvert = false;                          // ours is always the right way round
        } catch (const std::runtime_error& e) {
            logLine(e.what());                          // a frame without depth beats no frame
            map = DepthMap{};
        }
    }
    Found seen[kLights];
    renderLens(ws, lens, s, w, h, in.img, out, map.buf ? &map : nullptr, seen);
    for (int i = 0; i < s.lightCount; i++) if (s.lights[i].kind == LIGHT_PICTURE && s.lights[i].reach > 0) seenLights().add(s.lights[i], a.time, seen[i]);
    if (!plain)
        for (int y = 0; y < h; y++)
            std::memcpy(static_cast<char*>(dst->getPixelData()) + ptrdiff_t(y) * drb, &tmp[size_t(y) * w * 4], size_t(w) * 16);
    logFrame(be->name(), w, h);
}

// ---------------------------------------------------------------- viewer handles

// The host passes this along when it can draw for us. OpenFX 1.5 calls it a draw context.
thread_local OfxDrawContextHandle gDrawContext = nullptr;

// The few OpenGL calls the handles need, looked up in the library the host is
// already using. Without a current context nothing is drawn.
struct Gl {
    void* (*context)() = nullptr;
    void (*begin)(unsigned) = nullptr;
    void (*end)() = nullptr;
    void (*vertex)(double, double) = nullptr;
    void (*color)(float, float, float, float) = nullptr;
    void (*width)(float) = nullptr;
    void (*push)(unsigned) = nullptr;
    void (*pop)() = nullptr;
    void (*enable)(unsigned) = nullptr;
    void (*blend)(unsigned, unsigned) = nullptr;
    bool ok = false;
    Gl() {
#ifdef _WIN32
        void* lib = openLibrary("opengl32.dll");
        const char* ctx = "wglGetCurrentContext";
#elif defined(__APPLE__)
        void* lib = openLibrary("/System/Library/Frameworks/OpenGL.framework/OpenGL");
        const char* ctx = "CGLGetCurrentContext";
#else
        void* lib = openLibrary("libGL.so.1");
        const char* ctx = "glXGetCurrentContext";
#endif
        if (!lib) return;
        ok = true;
        auto get = [&](auto& f, const char* n) {
            f = reinterpret_cast<std::decay_t<decltype(f)>>(findSymbol(lib, n));
            ok = ok && f;
        };
        get(context, ctx); get(begin, "glBegin"); get(end, "glEnd"); get(vertex, "glVertex2d");
        get(color, "glColor4f"); get(width, "glLineWidth"); get(push, "glPushAttrib"); get(pop, "glPopAttrib");
        get(enable, "glEnable"); get(blend, "glBlendFunc");
    }
};

// Draws over the viewer: with the host's own tools where it has them, which works
// on any graphics system, or else with OpenGL.
class Painter {
public:
    Painter() {
        if (gDrawContext) suite_ = static_cast<const OfxDrawSuiteV1*>(OFX::fetchSuite(kOfxDrawSuite, 1, true));
        if (!suite_) {
            static const Gl gl;
            if (gl.ok && gl.context()) gl_ = &gl;
        }
        static std::once_flag once;
        std::call_once(once, [&] { logLine(std::string("Draws over the viewer with ") + (suite_ ? "the host's tools" : gl_ ? "OpenGL" : "nothing: the host offers no way")); });
        if (gl_) {
            gl_->push(0x00000001 | 0x00000004 | 0x00002000 | 0x00004000);      // colour, lines, switches and blending
            gl_->enable(0x0BE2);
            gl_->blend(0x0302, 0x0303);
        }
    }
    ~Painter() { if (gl_) gl_->pop(); }
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    explicit operator bool() const { return suite_ || gl_; }
    void color(float r, float g, float b, float a) {
        const OfxRGBAColourF c = {r, g, b, a};
        if (suite_) suite_->setColour(gDrawContext, &c); else gl_->color(r, g, b, a);
    }
    void width(float w) { if (suite_) suite_->setLineWidth(gDrawContext, w); else gl_->width(w); }
    void line(const std::vector<OfxPointD>& p) { draw(kOfxDrawPrimitiveLineStrip, 3, p); }
    void fill(const std::vector<OfxPointD>& p) { draw(kOfxDrawPrimitivePolygon, 9, p); }
    void text(const std::string& t, OfxPointD at) {
        if (suite_) suite_->drawText(gDrawContext, t.c_str(), &at, kOfxDrawTextAlignmentCenterH | kOfxDrawTextAlignmentBaseline);
    }
    bool hasText() const { return suite_ != nullptr; }

private:
    void draw(OfxDrawPrimitive kind, unsigned mode, const std::vector<OfxPointD>& p) {
        if (suite_) { suite_->draw(gDrawContext, kind, p.data(), int(p.size())); return; }
        gl_->begin(mode);
        for (auto& q : p) gl_->vertex(q.x, q.y);
        gl_->end();
    }
    const OfxDrawSuiteV1* suite_ = nullptr;
    const Gl* gl_ = nullptr;
};

// Drag the focus target, a light, or the line between original and result, in the viewer.
class Handles : public OFX::OverlayInteract {
public:
    Handles(OfxInteractHandle h, OFX::ImageEffect* e) : OverlayInteract(h), e_(e) {
        focus_ = e->fetchDouble2DParam("focusPoint");
        split_ = e->fetchDoubleParam("splitPos");
        for (const char* n : {"focusPoint", "splitPos", "focusPick", "view", "depthSource", "showOrder", "useFilters", "useLens", "useBlur", "showDepth", "useFlares", "flareMode", "lightCount"}) addParamToSlaveTo(e->getParam(n));
        for (int k = 0; k < kLights; k++) {
            lights_[k] = e->fetchDouble2DParam(lightName(k));
            for (const char* part : {"", "Size", "Reach", "Kind"}) addParamToSlaveTo(e->getParam(lightName(k, part)));
        }
        for (int k = 0; k < kFilterSlots; k++) addParamToSlaveTo(e->getParam(filterMenu(k)));
    }
    bool draw(const OFX::DrawArgs& a) override {
        const bool f = focusOn(a.time), s = splitOn(a.time);
        const std::vector<Placed> order = static_cast<LensPlugin*>(e_)->orderShown();
        const int lights = static_cast<LensPlugin*>(e_)->lightsShown(a.time);
        if (!f && !s && !lights && order.empty()) return false;
        Painter paint;
        if (!paint) return false;
        const OfxRectD r = frame(a.time);
        const double u = a.pixelScale.x, v = a.pixelScale.y;
        // a dark line under a light one shows on any picture
        for (int pass = 0; pass < 2; pass++) {
            paint.width(pass ? 1.5f : 3.5f);
            if (pass) paint.color(1, 0.85f, 0.4f, 1); else paint.color(0, 0, 0, 0.6f);
            if (s) {
                const double x = r.x1 + split_->getValueAtTime(a.time) / 100 * (r.x2 - r.x1);
                paint.line({{x, r.y1}, {x, r.y2}});
            }
            for (int k = 0; k < lights; k++) {
                bool on = true;
                const OfxPointD p = shining(k, a.time, r, on);
                if (pass) paint.color(1, 0.12f, 0.1f, on ? 1 : 0.4f);        // paler while the light is away
                const double wide = std::max(radius(k, a.time, r), 6 * u);
                std::vector<OfxPointD> ring;
                for (int i = 0; i <= 40; i++) ring.push_back({p.x + std::cos(i * 0.1570796) * wide, p.y + std::sin(i * 0.1570796) * wide});
                paint.line(ring);
                // a crosshair through the ring, open in the middle so that the lamp stays visible
                for (double end : {-1.0, 1.0}) {
                    paint.line({{p.x + end * 4 * u, p.y}, {p.x + end * (wide + 12 * u), p.y}});
                    paint.line({{p.x, p.y + end * 4 * v}, {p.x, p.y + end * (wide + 12 * v)}});
                }
                if (paint.hasText()) paint.text(std::to_string(k + 1), {p.x + wide * 0.7072 + 9 * u, p.y + wide * 0.7072 + 5 * v});
            }
            if (pass && lights) paint.color(1, 0.85f, 0.4f, 1);
            if (f) {
                const OfxPointD p = place(focus_, a.time, r);
                std::vector<OfxPointD> ring;
                for (int i = 0; i <= 40; i++) ring.push_back({p.x + std::cos(i * 0.1570796) * kRadius * u, p.y + std::sin(i * 0.1570796) * kRadius * v});
                paint.line(ring);
                paint.line({{p.x - 5 * u, p.y}, {p.x + 5 * u, p.y}});
                paint.line({{p.x, p.y - 5 * v}, {p.x, p.y + 5 * v}});
            }
        }
        if (!order.empty()) {
            // in the bottom left corner, always the same size on screen
            const double margin = 16;
            const Drawing d = drawFilters(order, float((r.x2 - r.x1) / u - 2 * margin), 7.5f, paint.hasText() ? 17.0f : 0.0f);
            for (auto& shape : d.shapes) {
                std::vector<OfxPointD> p;
                for (size_t i = 0; i < shape.x.size(); i++) p.push_back({r.x1 + (margin + shape.x[i]) * u, r.y1 + (margin + d.h - shape.y[i]) * v});
                paint.color(shape.rgba[0], shape.rgba[1], shape.rgba[2], shape.rgba[3]);
                paint.width(shape.width);
                if (shape.kind == Shape::FILL) paint.fill(p);
                else if (shape.kind == Shape::LINE) paint.line(p);
                else paint.text(shape.text, p[0]);
            }
        }
        return true;
    }
    bool penDown(const OFX::PenArgs& a) override {
        const OfxRectD r = frame(a.time);
        const OfxPointD q = a.penPosition;
        if (q.x < r.x1 || q.x > r.x2 || q.y < r.y1 || q.y > r.y2) return false;
        if (splitOn(a.time) &&
            std::fabs(q.x - r.x1 - split_->getValueAtTime(a.time) / 100 * (r.x2 - r.x1)) < 8 * a.pixelScale.x) drag_ = SPLIT;
        else if ((held_ = lightAt(q, a, r)) >= 0) drag_ = LIGHT;
        else if (focusOn(a.time)) drag_ = FOCUS;            // a click anywhere focuses there
        else return false;
        return penMotion(a);
    }
    bool penMotion(const OFX::PenArgs& a) override {
        if (drag_ == NONE) return false;
        const OfxRectD r = frame(a.time);
        auto unit = [](double v, double lo, double hi) { return std::min(std::max((v - lo) / std::max(hi - lo, 1.0), 0.0), 1.0); };
        const double x = unit(a.penPosition.x, r.x1, r.x2), y = unit(a.penPosition.y, r.y1, r.y2);
        if (drag_ == SPLIT) split_->setValue(x * 100);
        else if (drag_ == LIGHT) lights_[held_]->setValue(x, y);
        else focus_->setValue(x, y);
        return true;
    }
    bool penUp(const OFX::PenArgs&) override {
        const bool was = drag_ != NONE;
        drag_ = NONE;
        return was;
    }

private:
    static constexpr double kRadius = 18;
    enum Drag { NONE, FOCUS, SPLIT, LIGHT } drag_ = NONE;
    int held_ = -1;
    OfxRectD frame(double t) { return e_->fetchClip(kOfxImageEffectSimpleSourceClipName)->getRegionOfDefinition(t); }
    bool focusOn(double t) { return static_cast<LensPlugin*>(e_)->picking(t); }
    bool splitOn(double) {
        int v;
        e_->fetchChoiceParam("view")->getValue(v);
        return v == VIEW_SPLIT;
    }
    // Where the light is, if a render has found it, or else where the user put it.
    OfxPointD shining(int k, double t, const OfxRectD& r, bool& on) {
        OfxPointD p;
        lights_[k]->getValueAtTime(t, p.x, p.y);
        Light l;
        const double reach = e_->fetchDoubleParam(lightName(k, "Reach"))->getValueAtTime(t);
        l.x = float(p.x); l.y = float(p.y);
        l.reach = float(reach) / 100 * (float(reach) / 100);
        int kind;
        e_->fetchChoiceParam(lightName(k, "Kind"))->getValueAtTime(t, kind);
        Found f;
        on = true;
        if (kind == LIGHT_PICTURE && l.reach > 0 && seenLights().find(l, t, f)) {
            on = f.sure > 0;
            p = {f.x, f.y};
        }
        return {r.x1 + p.x * (r.x2 - r.x1), r.y1 + p.y * (r.y2 - r.y1)};
    }
    double radius(int k, double t, const OfxRectD& r) {
        return 0.2 * std::max(r.x2 - r.x1, r.y2 - r.y1) * std::max(e_->fetchDoubleParam(lightName(k, "Size"))->getValueAtTime(t) / 100, 0.005);
    }
    // The closest one whose circle, or a finger's width around its middle, is under the pen.
    int lightAt(const OfxPointD& q, const OFX::PenArgs& a, const OfxRectD& r) {
        int best = -1;
        double least = 1e30;
        for (int k = 0; k < static_cast<LensPlugin*>(e_)->lightsShown(a.time); k++) {
            bool on;
            const OfxPointD p = shining(k, a.time, r, on);
            const double d = std::hypot(q.x - p.x, q.y - p.y);
            if (d < least && d <= std::max(radius(k, a.time, r), 14 * a.pixelScale.x)) { least = d; best = k; }
        }
        return best;
    }
    OfxPointD place(OFX::Double2DParam* at, double t, const OfxRectD& r) {
        OfxPointD p;
        at->getValueAtTime(t, p.x, p.y);
        return {r.x1 + p.x * (r.x2 - r.x1), r.y1 + p.y * (r.y2 - r.y1)};
    }
    OFX::ImageEffect* e_;
    OFX::Double2DParam* focus_;
    OFX::DoubleParam* split_;
    OFX::Double2DParam* lights_[kLights];
};
constexpr double Handles::kRadius;
class HandlesDescriptor : public OFX::DefaultEffectOverlayDescriptor<HandlesDescriptor, Handles> {
public:
    // The OFX library is older than the draw context, so take it out on the way.
    static OfxStatus entry(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle out) {
        static const auto props = static_cast<const OfxPropertySuiteV1*>(OFX::fetchSuite(kOfxPropertySuite, 1, true));
        void* context = nullptr;
        if (in && props && !std::strcmp(action, kOfxInteractActionDraw) && props->propGetPointer(in, kOfxInteractPropDrawContext, 0, &context) != kOfxStatOK) context = nullptr;
        gDrawContext = static_cast<OfxDrawContextHandle>(context);
        const OfxStatus s = overlayInteractMainEntry(action, handle, in, out);
        gDrawContext = nullptr;
        return s;
    }
    OfxPluginEntryPoint* getMainEntry() override { return entry; }
};

// ---------------------------------------------------------------- description

class Factory : public OFX::PluginFactoryHelper<Factory> {
public:
    Factory() : PluginFactoryHelper<Factory>(PRODUCT_ID, VERSION_MAJOR, VERSION_MINOR) {}
    void load() override {
        depth::setFolder(resourceFolder());
        const OFX::ImageEffectHostDescription* h = OFX::getImageEffectHostDescription();
        if (h) logLine("Loaded in " + h->hostLabel + " " + h->versionLabel);
    }
    void unload() override { depth::finish(); }
    void describe(OFX::ImageEffectDescriptor& d) override {
        d.setLabels(PRODUCT_NAME, PRODUCT_NAME, PRODUCT_NAME);
        d.getPropertySet().propSetString(kOfxPropIcon, PRODUCT_ID ".png", 1, false);
        d.setPluginGrouping(PRODUCT_MAKER);
        d.setPluginDescription("Vintage lens looks: swirl, soap bubbles, ovals, streaks, glow and glass colour. " LENS_NOTE);
        d.addSupportedContext(OFX::eContextFilter);
        d.addSupportedContext(OFX::eContextGeneral);
        d.addSupportedBitDepth(OFX::eBitDepthFloat);
        d.setSingleInstance(false);
        d.setHostFrameThreading(false);
        d.setSupportsMultiResolution(false);
        d.setSupportsTiles(false);
        d.setTemporalClipAccess(true);
        d.setRenderTwiceAlways(false);
        d.setSupportsMultipleClipPARs(false);
        d.setRenderThreadSafety(OFX::eRenderFullySafe);
        d.setOverlayInteractDescriptor(new HandlesDescriptor);
        // the same for hosts that draw for the plugin; others do not know the name
        d.getPropertySet().propSetPointer(kOfxImageEffectPluginPropOverlayInteractV2, reinterpret_cast<void*>(&HandlesDescriptor::entry), 0, false);
#ifdef __APPLE__
        d.setSupportsMetalRender(true);
#else
        d.setSupportsOpenCLBuffersRender(true);
#ifdef PLUGIN_CUDA
        d.setSupportsCudaRender(true);
        d.setSupportsCudaStream(true);
#endif
#endif
    }
    void describeInContext(OFX::ImageEffectDescriptor& d, OFX::ContextEnum) override;
    OFX::ImageEffect* createInstance(OfxImageEffectHandle h, OFX::ContextEnum) override { return new LensPlugin(h); }
};

void Factory::describeInContext(OFX::ImageEffectDescriptor& d, OFX::ContextEnum) {
    for (const char* n : {kOfxImageEffectSimpleSourceClipName, "Depth", kOfxImageEffectOutputClipName}) {
        OFX::ClipDescriptor* c = d.defineClip(n);
        c->addSupportedComponent(OFX::ePixelComponentRGBA);
        c->setSupportsTiles(false);
        if (!std::strcmp(n, kOfxImageEffectSimpleSourceClipName)) c->setTemporalClipAccess(true);
        if (!std::strcmp(n, "Depth")) c->setOptional(true);
    }

    OFX::PageParamDescriptor* page = d.definePageParam("Controls");
    OFX::GroupParamDescriptor* group = nullptr;
    auto add = [&](OFX::ParamDescriptor& p) {
        if (group) p.setParent(*group);
        page->addChild(p);
        paramNames().insert(p.getName());
    };
    auto open = [&](const char* id, const char* label, bool expanded) {
        group = d.defineGroupParam(id);
        group->setLabels(label, label, label);
        group->setOpen(expanded);
    };
    auto slider = [&](const char* id, const char* label, double def, double lo, double hi, const char* hint) {
        OFX::DoubleParamDescriptor* p = d.defineDoubleParam(id);
        p->setLabels(label, label, label);
        p->setDefault(def);
        p->setRange(lo, hi);
        p->setDisplayRange(lo, hi);
        p->setIncrement(1);
        p->setDigits(1);
        p->setHint(hint);
        add(*p);
    };
    auto check = [&](const char* id, const char* label, bool def, const char* hint) {
        OFX::BooleanParamDescriptor* p = d.defineBooleanParam(id);
        p->setLabels(label, label, label);
        p->setDefault(def);
        p->setHint(hint);
        add(*p);
    };
    auto menu = [&](const char* id, const char* label, std::initializer_list<const char*> options, int def, const char* hint) {
        OFX::ChoiceParamDescriptor* p = d.defineChoiceParam(id);
        p->setLabels(label, label, label);
        for (auto o : options) p->appendOption(o);
        p->setDefault(def);
        p->setAnimates(false);
        p->setHint(hint);
        add(*p);
    };
    auto button = [&](const char* id, const char* label, const char* hint) {
        OFX::PushButtonParamDescriptor* p = d.definePushButtonParam(id);
        p->setLabels(label, label, label);
        p->setHint(hint);
        add(*p);
    };
    auto point = [&](const char* id, const char* label, double def, double lo, double hi, const char* hint) {
        OFX::Double2DParamDescriptor* p = d.defineDouble2DParam(id);
        p->setLabels(label, label, label);
        p->setDefault(def, def);
        p->setRange(lo, lo, hi, hi);
        p->setDisplayRange(lo, lo, hi, hi);
        p->setIncrement(0.005);
        p->setDigits(3);
        p->setHint(hint);
        add(*p);
    };

    auto hidden = [&](const char* id) {
        OFX::StringParamDescriptor* p = d.defineStringParam(id);
        p->setLabels(id, id, id);
        p->setIsSecret(true);
        p->setAnimates(false);
        p->setDefault("");
        add(*p);
    };

    // What concerns the whole picture comes first, then one group for each subject.
    menu("pictureQuality", "Quality", {"Best", "Draft"}, QUALITY_BEST, "Best is slow to play. Draft is faster, most of all with Playback, Timeline Proxy Resolution on Half, but it also exports as a draft. Go back to Best before you export.");
    {   // hosts give effects no say in the color of a text, but the sign is red by itself
        OFX::StringParamDescriptor* p = d.defineStringParam("qualityNote");
        p->setLabels(u8"\U0001F534 DRAFT", u8"\U0001F534 DRAFT", u8"\U0001F534 DRAFT");
        p->setStringType(OFX::eStringTypeLabel);
        p->setAnimates(false);
        p->setEvaluateOnChange(false);
        p->setDefault("WILL AFFECT FINAL RENDER QUALITY");
        p->setHint("A clip left on Draft is exported as a draft.");
        add(*p);
    }
    menu("footage", "Footage", {"Linear", "Rec.709 (Gamma 2.4)", "Gamma 2.2", "sRGB", "DaVinci Intermediate", "ARRI LogC3",
                                "ARRI LogC4", "Sony S-Log3", "ACEScct", "Panasonic V-Log"}, 1,
         "How the picture is encoded where this effect sits. If it already looks normal in the viewer, leave this on Rec.709.");
    menu("view", "View", {"Result", "Split: Original | Result", "Depth and Focus (Green Is Sharp)", "Skin Mask", "Flares Only", "Depth Map (Black and White)"}, 0, "What to show. In the depth views white is near. Set back to Result before export.");
    slider("splitPos", "Split Position", 50, 0, 100, "Where the original ends and the result begins. You can also drag the line in the viewer.");

    open("lensGroup", "Lens", true);
    {
        auto choices = [&](const std::string& id, const char* label, const std::vector<std::string>& options, int def, const char* hint) {
            OFX::ChoiceParamDescriptor* p = d.defineChoiceParam(id);
            p->setLabels(label, label, label);
            for (auto& o : options) p->appendOption(o);
            p->setDefault(def);
            p->setAnimates(false);
            p->setHint(hint);
            add(*p);
        };
        check("useLens", "Use Lens", true, "Off leaves out the lens and its background blur. Filters still work.");
        for (auto& m : menus().menus())
            choices(m.id, m.label.c_str(), m.options, m.start,
                    m.id == "lensType" ? "What kind of lens to shoot through." : m.label == "Manufacturer" ? "Who made the lens. A maker with one lens shows that lens here." :
                    m.label == "Lens" ? "The lens or set to shoot through." :
                    menus().isIris(m.id) ? "The marks on this lens. Closing it down shrinks the background blur, sharpens and brightens the edges and gives the blades their shape. The exposure stays as it is." : "Which lens of the set. Longer blurs the background more, wider bends the picture more.");
        hidden("lensId");
    }
    button("previous", "Previous Lens", "Step back through the lenses.");
    button("next", "Next Lens", "Step through the lenses.");
    slider("strength", "Lens Strength", 100, 0, 200, "0 is off, 100 is the lens as it is, 200 exaggerates it.");
    slider("skin", "Protect Skin", 35, 0, 100, "Keeps the lens color away from faces.");
    {
        OFX::StringParamDescriptor* p = d.defineStringParam("lensNote");
        p->setLabels("Lens Makers", "Lens Makers", "Lens Makers");
        p->setStringType(OFX::eStringTypeLabel);
        p->setAnimates(false);
        p->setEvaluateOnChange(false);
        p->setDefault("Not affiliated with them or endorsed by them");
        p->setHint(LENS_NOTE);
        add(*p);
    }

    // from top to bottom, the way to dial it in: look at it, choose the focus, set the levels
    open("depthGroup", "Depth and Focus", true);
    check("useBlur", "Use Background Blur", true, "Off saves the time the depth map takes.");
    slider("blur", "Background Blur", 30, 0, 100, "How far out of focus the background gets. The lens decides what the blur looks like.");
    check("focusPick", "Pick Focus in Viewer", false, "Click or drag in the viewer to choose what stays sharp. Focus Distance and Focus Breathing rest meanwhile.");
    point("focusPoint", "Focus Point", 0.5, 0, 1, "What stays sharp: across and up, 0 to 1 from the bottom left.");
    slider("focus", "Focus Distance", 75, 0, 100, "0 is far away, 100 is right at the camera. Keyframe it for a focus pull.");
    slider("focusRange", "Focus Range", 20, 0, 100, "How much stays sharp around the focus.");
    menu("depthSource", "Depth Map", {"Built-in", "Connected Input", "Off"}, 0, "Where the depth for background blur comes from.");
    check("showDepth", "Show Depth Map", false, "Shows the depth map alone, in black and white: white is near, black is far. Turn it off before export.");
    {
        OFX::StringParamDescriptor* p = d.defineStringParam("depthNote");
        p->setLabels("Status", "Status", "Status");
        p->setStringType(OFX::eStringTypeLabel);
        p->setAnimates(false);
        p->setEvaluateOnChange(false);
        p->setDefault("");
        add(*p);
    }
    slider("depthFar", "Black Point (Far)", 0, 0, 99, "Raise it until the background is black. Everything darker counts as farthest.");
    slider("depthNear", "White Point (Near)", 100, 1, 100, "Lower it until the nearest thing is white. Everything brighter counts as nearest.");
    slider("depthBalance", "Midtones", 0, -100, 100, "Up makes the middle of the map brighter, so nearer. Down pushes it away.");
    slider("edgeClean", "Edge Cleanup", 50, 0, 100, "Fits the depth map to edges in the picture.");
    slider("depthSmooth", "Flicker Smoothing", 50, 0, 100, "Steadies the built-in depth map using the two frames before.");
    check("depthInvert", "Invert Connected Depth", false, "For connected maps where near is black.");

    const char* th = "100 is as the lens does it. Above 200 it climbs fast, far beyond the real lens.";
    open("traits", "Fine Tune", false);
    slider("highlights", "Highlight Boost", 50, 0, 150, "Brightens lamps in the blur and flares, as if they were never clipped. Above 100 it climbs fast.");
    slider("mSwirl", "Swirl", 100, 0, 300, th);
    slider("mBokeh", "Blur Character", 100, 0, 300, "Rings, bright edges and texture inside blurred lights. 0 is a plain, even disc, 100 is as the lens does it. Above 200 it climbs fast.");
    slider("mSqueeze", "Oval Blur", 100, 0, 300, th);
    slider("mGlow", "Glow", 100, 0, 300, th);
    slider("mVeil", "Haze", 100, 0, 300, th);
    slider("mSoft", "Soft Edges", 100, 0, 300, th);
    slider("mCa", "Color Fringing", 100, 0, 300, th);
    slider("mDist", "Distortion", 100, 0, 300, th);
    slider("mVig", "Vignette", 100, 0, 300, th);
    slider("mColour", "Glass Color", 100, 0, 300, th);
    slider("mBreathe", "Focus Breathing", 100, 0, 300, "The picture grows and shrinks as Focus Distance changes. Keyframe the focus to see it move.");
    point("centre", "Lens Shift", 0, -0.5, 0.5, "Moves the centre of the lens. Can be animated.");

    slider("rmDist", "Remove Distortion", 0, -100, 100, "For the lens the clip was shot with. Positive straightens barrel bending, negative straightens pincushion.");
    slider("rmVig", "Remove Vignette", 0, 0, 100, "Brightens corners that the lens the clip was shot with darkened.");
    slider("rmCa", "Remove Color Fringing", 0, -100, 100, "For the lens the clip was shot with. Lines the red and blue edges back up.");

    open("flareGroup", "Flares", false);
    check("useFlares", "Use Flares", true, "Off leaves out all flares of the lens. Your lights and settings stay for when you turn it back on. Star and streak filters still work.");
    menu("flareMode", "Flares From", {"Auto: Real Lights", "Manual: Your Lights", "Both"}, FLARES_AUTO, "Auto finds lamps, the sun and other direct light by itself. Manual flares only where you put a light. Both adds yours to the ones found.");
    slider("flareThreshold", "Light Threshold", 50, 0, 100, "How bright something must be to flare, streak or star. Lower it if nothing does, raise it if too much does.");
    slider("mStreak", "Streaks", 100, 0, 300, th);
    slider("streakLength", "Streak Length", 100, 0, 200, "100 is as the lens does it.");
    slider("mGhost", "Ghosts and Rings", 100, 0, 300, "Reflections of bright lamps inside the lens. 100 is as the lens does it, which is faint with good coatings. Above 200 it climbs fast.");
    slider("flareHue", "Flare Color Shift", 0, -180, 180, "Turns the colors of the flares. 0 is as the lens does it.");
    button("addLight", "Add Light", "One more light to place, up to 8.");
    button("removeLight", "Remove Light", "Takes the last light away.");
    hidden("lightCount");
    {
        OFX::StringParamDescriptor* p = d.defineStringParam("trackNote");
        p->setLabels("Tracker", "Tracker", "Tracker");
        p->setStringType(OFX::eStringTypeLabel);
        p->setAnimates(false);
        p->setEvaluateOnChange(false);
        p->setDefault("Not used yet");
        add(*p);
    }
    for (int i = 0; i < kLights; i++) {
        const std::string label = "Light " + std::to_string(i + 1);
        auto part = [&](const char* id, const char* name, double def, double lo, double hi, const char* hint) { slider(lightName(i, id).c_str(), (label + name).c_str(), def, lo, hi, hint); };
        point(lightName(i).c_str(), label.c_str(), kLightPlaces[i], 0, 1, "Drag the crosshair in the viewer onto a light, and it locks on and follows. Keyframe it, or use Track, if the light travels far. If you do not see it, turn on the Open FX Overlay in the viewer.");
        menu(lightName(i, "Kind").c_str(), (label + " Source").c_str(), {"Light in the Picture", "Always On"}, LIGHT_PICTURE, "Light in the Picture flares with the light at the crosshair, follows it, and stops when it goes out or something passes in front. Always On is a lamp of its own.");
        part("Size", " Size", 20, 1, 100, "Of the circle, or of the lamp when it is always on.");
        part("Reach", " Reach", 40, 0, 100, "How far around the crosshair to look for the light. It is followed as long as it stays in there. 0 looks only inside the circle, where it is.");
        button(lightName(i, "Track").c_str(), (label + " Track").c_str(), "For a light that travels far. Follows the light under the crosshair through the clip, from this frame on to the end and back to the start, and saves the way as keyframes.");
        part("Gain", " Brightness", 100, 0, 400, "How strongly it flares. Can be keyframed.");
        part("Warm", " Warmth", 0, -100, 100, "Down is bluer, up is more orange.");
        part("Streak", " Streaks", 100, 0, 200, "The lines from this light only.");
        part("Ghost", " Ghosts", 100, 0, 200, "The reflections from this light only.");
    }

    open("filterGroup", "Filters", false);
    check("useFilters", "Use Filters", true, "Turns all filters on or off together.");
    {
        OFX::StringParamDescriptor* p = d.defineStringParam("filterOrder");
        p->setLabels("Filter Order", "Filter Order", "Filter Order");
        p->setStringType(OFX::eStringTypeLabel);
        p->setAnimates(false);
        p->setEvaluateOnChange(false);
        p->setDefault("");
        p->setHint("The order the light goes through them.");
        add(*p);
    }
    check("showOrder", "Show Filter Order", true, "Draws the filters over the viewer, in order. Never part of the picture or the export. If you do not see it, turn on the Open FX Overlay in the viewer.");
    for (int i = 0; i < kFilterSlots; i++) {
        const std::string id = filterMenu(i), label = "Filter " + std::to_string(i + 1);
        const std::string title = label + (i ? "" : " (Front)");
        OFX::ChoiceParamDescriptor* p = d.defineChoiceParam(id);
        p->setLabels(title, title, title);
        p->appendOption("None");
        for (auto& f : filterDb().filters()) p->appendOption(f.group + ": " + f.name);
        p->setDefault(0);
        p->setAnimates(false);
        p->setHint("Glass in front of the lens. Filter 1 is the front one, the last is nearest the lens. Not affected by Lens Strength.");
        add(*p);
        hidden((id + "Id").c_str());
        menu((id + "Strength").c_str(), (label + " Strength").c_str(), {"1/8", "1/4", "1/2", "1", "2"}, 2, "Strengths as sold: 1/8 is barely there, 2 is heavy.");
    }
    button("addFilter", "Add Filter", "Shows one more filter, up to 10.");
    button("removeFilter", "Remove Filter", "Takes the last filter away.");
    hidden("filterCount");
    slider("starAngle", "Star Angle", 45, 0, 180, "Turns the points of star filters and nets.");
    slider("starLength", "Star Length", 100, 0, 200, "Length of stars and streaks from filters.");
    slider("gradPos", "Grad Position", 60, 0, 100, "Where a graduated filter fades, from the bottom of the frame.");
    slider("gradAngle", "Grad Angle", 0, -180, 180, "0 darkens the top.");
    slider("gradSoft", "Grad Softness", 40, 0, 100, "How gradual the fade is.");
    check("diopter", "Split Diopter", false, "A second focus distance on one side of the frame, like half a close-up lens. Works with Background Blur.");
    slider("diopterFocus", "Diopter Focus", 10, 0, 100, "Focus distance behind the diopter. 0 is far away, 100 is right at the camera.");
    slider("diopterPos", "Diopter Position", 50, 0, 100, "Where the seam sits.");
    slider("diopterAngle", "Diopter Angle", 0, -180, 180, "Turns the seam. 180 swaps the sides.");
}

}  // namespace

void OFX::Plugin::getPluginIDs(OFX::PluginFactoryArray& ids) {
    static Factory f;
    ids.push_back(&f);
}
