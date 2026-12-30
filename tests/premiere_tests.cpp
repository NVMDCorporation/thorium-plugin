// The Premiere control panel and picture conversion. Runs on any machine.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>

#include "check.h"
#include "frame.h"
#include "gpuhost.h"
#include "scene.h"

namespace {

using panel::controls;
using panel::indexOf;

double& at(panel::Values& v, const std::string& id) { return v[size_t(indexOf(id))].x; }
std::vector<int> pick(panel::Values& v, const std::string& id, double x) { at(v, id) = x; return panel::changed(v, indexOf(id)); }
std::vector<std::string> makerIds() {
    std::vector<std::string> r;
    for (auto& c : controls()) if (c.id.rfind("maker", 0) == 0) r.push_back(c.id);
    return r;
}
const std::vector<std::string> kMakerIds = makerIds();
std::string setMenu(const panel::Values& v) {
    const auto show = panel::visible(v);
    for (size_t i = 0; i < show.size(); i++) if (show[i] && controls()[i].label == "Lens") return controls()[i].id;
    return "";
}
std::string shownFocal(const panel::Values& v) {
    const auto show = panel::visible(v);
    std::string found;
    for (size_t i = 0; i < show.size(); i++)
        if (show[i] && controls()[i].id.rfind("mm_", 0) == 0) { check(found.empty(), "one focal menu at a time"); found = controls()[i].id; }
    return found;
}

void testControls() {
    std::set<int> numbers;
    std::set<std::string> ids;
    int depth = 0;
    for (auto& c : controls()) {
        check(c.number >= 1 && c.number <= 9999 && numbers.insert(c.number).second, c.id + ": number is free and allowed");
        check(ids.insert(c.id).second, c.id + ": id is free");
        check(c.label.size() <= 31 || c.type == panel::BUTTON, c.id + ": label fits");
        for (auto& o : c.options) check(!o.empty() && o.find('|') == std::string::npos && o[0] != '(', c.id + ": menu entry " + o);
        if (c.type != panel::GROUP && c.type != panel::GROUP_END && c.type != panel::BUTTON && c.type != panel::ART)
            check(c.def >= c.lo && c.def <= c.hi, c.id + ": default is in range");
        depth += c.type == panel::GROUP ? 1 : c.type == panel::GROUP_END ? -1 : 0;
        check(depth == 0 || depth == 1, c.id + ": groups");
    }
    check(depth == 0, "groups are closed");
    check(controls().back().type == panel::PROBE, "the probe is last");
}

void testLenses() {
    // the start state is what choosing the same lens gives
    panel::Values v = panel::defaults();
    check(panel::look(v).lens->id == "helios44", "first lens");
    pick(v, "lensType", at(v, "lensType"));                // notes which edition of the menus this is
    check(pick(v, "lensType", at(v, "lensType")).empty(), "choosing the same type changes nothing");

    // Next visits every lens once and comes back, Previous undoes it
    std::set<std::string> seen;
    size_t entries = 0;
    for (auto s : kMakerIds) entries += controls()[size_t(indexOf(s))].options.size();
    for (auto& c : controls()) if (c.label == "Lens") entries += c.options.size() - 1;
    const std::string first = panel::look(v).lens->id;
    for (size_t i = 0; i < entries; i++) {
        const std::string was = panel::look(v).lens->id;
        panel::changed(v, indexOf("next"));
        const std::string now = panel::look(v).lens->id;
        check(seen.insert(now).second, "Next shows a new lens: " + now);
        panel::Values w = v;
        panel::changed(w, indexOf("previous"));
        const std::string a = panel::look(w).lens->id;
        check(a.substr(0, a.find('@')) == was.substr(0, was.find('@')) || a != now, "Previous goes back from " + now);
        shownFocal(v);
    }
    std::printf("%d menu entries\n", int(entries));

    // each menu entry and focal length selects a lens of its own
    std::set<const Lens*> all;
    for (size_t s = 0; s < kMakerIds.size(); s++) {
        pick(v, "lensType", double(s));
        for (size_t m = 0; m < controls()[size_t(indexOf(kMakerIds[s]))].options.size(); m++)
        for (size_t e = 0; ; e++) {
            pick(v, kMakerIds[s], double(m));
            const std::string sets = setMenu(v);
            if (e >= (sets.empty() ? 1 : controls()[size_t(indexOf(sets))].options.size())) break;
            if (!sets.empty()) pick(v, sets, double(e));
            const std::string f = shownFocal(v);
            const size_t n = f.empty() ? 1 : controls()[size_t(indexOf(f))].options.size();
            for (size_t k = 0; k < n; k++) {
                if (!f.empty()) pick(v, f, double(k));
                const Lens* l = panel::look(v).lens;
                check(all.insert(l).second, "lens of its own: " + l->id);
                if (!f.empty()) check(controls()[size_t(indexOf(f))].options[k].rfind(l->focal, 0) == 0, l->id + ": focal length matches the menu");
            }
        }
    }

    // a saved project keeps its lens when the menus have moved since
    v = panel::defaults();
    pick(v, "lensType", 1);
    pick(v, "makerPhoto", 3);
    const Lens* chosen = panel::look(v).lens;
    panel::Values moved = panel::defaults();
    pick(moved, "lensType", 1);
    pick(moved, "makerPhoto", 7);
    at(moved, "lensKey") = at(v, "lensKey");
    check(panel::look(moved).lens == chosen, "a saved lens survives a longer menu");
    moved = panel::defaults();
    at(moved, "lensKey") = at(v, "lensKey"); at(moved, "lensPlace") = 10070;
    check(panel::look(moved).lens == chosen, "and one from before there were manufacturers");
    // a lens that waits for better data is in no menu, but projects that use one keep it
    moved = panel::defaults();
    unsigned key = 2166136261u;
    for (char c : std::string("cseries")) key = (key ^ unsigned(c)) * 16777619u;
    at(moved, "lensKey") = (key ^ (key >> 24)) & 0xFFFFFF; at(moved, "lensPlace") = 1000000 + ((2 * 64 + 9) * 32 + 1) * 16;
    pick(moved, "strength", 90);
    check(panel::look(moved).lens->id == "cseries", "a hidden lens stays in its project");
    pick(moved, "makerPhoto", 3);
    check(!panel::look(moved).lens->waiting && panel::look(moved).lens->id != "cseries", "until another one is chosen");
}

void testIris() {
    panel::Values v = panel::defaults();
    auto ring = [&] {
        const auto show = panel::visible(v);
        std::string found;
        for (size_t i = 0; i < show.size(); i++)
            if (show[i] && controls()[i].id.rfind("iris_", 0) == 0) { check(found.empty(), "one aperture menu at a time"); found = controls()[i].id; }
        return found;
    };
    auto mark = [&] { return controls()[size_t(indexOf(ring()))].options[size_t(at(v, ring()))]; };
    check(mark() == "f/2 (wide open)" && panel::look(v).settings.closed == 0, "starts wide open: " + mark());
    pick(v, ring(), 3);
    check(mark() == "f/5.6" && std::fabs(panel::look(v).settings.closed - 3) < 0.05f, "three stops down");
    for (int i = 0; i < 400; i++) {
        panel::changed(v, indexOf("next"));
        const panel::Look l = panel::look(v);
        if (l.lens->marks.empty()) { check(ring().empty(), l.lens->id + ": no iris, no menu"); continue; }
        check(!ring().empty() && controls()[size_t(indexOf(ring()))].options.size() == l.lens->marks.size(), l.lens->id + ": its own marks");
    }
    check(panel::look(v).settings.best && !panel::look(v).settings.draft, "the best quality unless the user picks Draft");
    pick(v, "pictureQuality", QUALITY_DRAFT);
    check(!panel::look(v).settings.best && panel::look(v).settings.draft, "Draft");
}

void testPanel() {
    panel::Values v = panel::defaults();
    auto shown = [&](const char* id) { return bool(panel::visible(v)[size_t(indexOf(id))]); };
    for (auto id : {"lensPlace", "lensKey", "probe", "splitPos", "focusPoint", "filter1Strength", "starAngle", "gradPos", "diopterPos"}) check(!shown(id), std::string(id) + " starts hidden");
    check(shown("strength") && shown("focus") && shown("diopter"), "main controls are shown");
    at(v, "view") = 1;
    check(shown("splitPos"), "split position");
    at(v, "focusPick") = 1;
    check(shown("focusPoint") && !shown("focus"), "focus point replaces the slider");
    at(v, "depthSource") = 1;
    check(!shown("focusPoint") && !shown("diopter") && !shown("showDepth"), "no depth, no focus");
    at(v, "showDepth") = 1;
    check(panel::look(v).settings.view == VIEW_SPLIT, "nothing to show without depth");
    at(v, "depthSource") = 0;
    check(panel::look(v).settings.view == VIEW_MATTE && panel::look(v).depth, "the depth map alone");
    at(v, "showDepth") = 0;
    at(v, "depthSource") = 0;
    auto& names = controls()[size_t(indexOf("filter1"))].options;
    for (size_t i = 1; i < names.size(); i++) {
        pick(v, "filter1", double(i));
        const panel::Look l = panel::look(v);
        check(l.settings.filters[0].filter && names[i] == l.settings.filters[0].filter->group + ": " + l.settings.filters[0].filter->name, "filter " + names[i]);
        check(shown("filter1Strength"), "filter strength is shown");
        check(shown("gradPos") == (l.settings.filters[0].filter->kind == "grad"), "grad controls for " + names[i]);
    }
    pick(v, "filter1", 0);
    check(!panel::look(v).settings.filters[0].filter, "no filter");
    check(shown("pictureQuality") && shown("qualityNote"), "the line about Draft is on screen");
    at(v, "blur") = 0;
    check(!panel::look(v).depth, "no blur needs no depth map");
    v = panel::defaults();
    check(shown("filter2") && !shown("filter3") && shown("addFilter") && !shown("removeFilter"), "two filters to start with");
    panel::changed(v, indexOf("addFilter"));
    check(shown("filter3") && !shown("filter4") && shown("removeFilter"), "Add Filter");
    pick(v, "filter3", 1);
    panel::changed(v, indexOf("removeFilter"));
    check(!shown("filter3") && at(v, "filter3") == 0 && !panel::look(v).settings.filters[2].filter && !shown("removeFilter"), "Remove Filter clears it");
    pick(v, "filter1", 1); pick(v, "filter10", 2);
    check(shown("filter2") && shown("filter9") && shown("filter10Strength"), "slots in use are shown");
    check(panel::look(v).settings.filters[kFilterSlots - 1].filter != nullptr, "the last slot works");
    {
        panel::Values all = v;
        for (int k = 0; k < kFilterSlots; k++) pick(all, ("filter" + std::to_string(k + 1)).c_str(), k + 1);
        const panel::Look l = panel::look(all);
        const auto order = panel::order(all);
        bool same = order.size() == size_t(kFilterSlots);
        for (int k = 0; same && k < kFilterSlots; k++) same = order[size_t(k)].filter == l.settings.filters[k].filter && order[size_t(k)].number == k + 1 && (!k || l.settings.filters[k].filter != l.settings.filters[k - 1].filter);
        check(same, "ten different filters, in the order of the menus");
    }
    at(v, "useFilters") = 0;
    check(!shown("filter1") && !panel::look(v).settings.filters[0].filter, "filters off");
    pick(v, "lensType", 2);
    panel::changed(v, indexOf("lensType"));
    check(shown("flareMode") && shown("streakLength") && !shown("light1") && panel::look(v).settings.lightCount == 0, "automatic flares have no lights to place");
    pick(v, "flareMode", FLARES_MANUAL);
    check(shown("light1") && shown("light1Kind") && !shown("light2") && shown("addLight"), "manual starts with one light");
    panel::changed(v, indexOf("addLight"));
    v[size_t(indexOf("light2"))] = {0.2, 0.9}; at(v, "light2Gain") = 250; pick(v, "light2Kind", LIGHT_ALWAYS);
    {
        const Settings s = panel::look(v).settings;
        check(shown("light2Ghost") && s.flareMode == FLARES_MANUAL && s.lightCount == 2 && s.lights[1].x == 0.2f && s.lights[1].y == 0.9f && s.lights[1].gain == 2.5f && s.lights[1].kind == LIGHT_ALWAYS, "Add Light");
    }
    for (int k = 0; k < 9; k++) panel::changed(v, indexOf("addLight"));
    check(shown("light8") && !shown("addLight") && panel::look(v).settings.lightCount == kLights, "up to eight");
    check(shown("light1Reach") && !shown("light2Reach") && std::fabs(panel::look(v).settings.lights[0].reach - 0.16f) < 1e-4f, "a light in the picture is followed");
    {
        const double count = at(v, "lightCount");
        at(v, "useFlares") = 0;
        const Settings s = panel::look(v).settings;
        Params p;
        std::vector<Ray> rays;
        buildParams(*panel::look(v).lens, s, 1920, 1080, false, p, &rays);
        check(rays.empty() && p.ghostCount == 0 && p.haloGain == 0 && p.lightCount == 0, "the switch turns every flare off");
        check(shown("useFlares") && !shown("flareMode") && !shown("light1") && !shown("mStreak") && !shown("mGhost") && at(v, "lightCount") == count, "and keeps the lights");
        at(v, "useFlares") = 1;
        check(shown("light1") && shown("mStreak") && panel::look(v).settings.lightCount == int(count), "and back on");
    }
    for (int k = 0; k < 9; k++) panel::changed(v, indexOf("removeLight"));
    check(!shown("light1") && !shown("removeLight") && panel::look(v).settings.lightCount == 0, "Remove Light");
    pick(v, "flareMode", FLARES_AUTO);
    pick(v, "lensType", 0);
    panel::changed(v, indexOf("lensType"));
    at(v, "useBlur") = 0;
    check(!shown("blur") && !panel::look(v).depth && panel::look(v).settings.strength == 1, "blur off");
    check(!shown("mBokeh") && !shown("focusRange") && !shown("diopter") && !shown("depthSmooth") && shown("showDepth") && shown("mGlow"), "nothing about blur without blur");
    at(v, "showDepth") = 1;
    check(shown("focusRange") && shown("depthNear"), "but the map can still be dialled in");
    at(v, "showDepth") = 0;
    at(v, "useLens") = 0;
    check(!shown("mGlow") && !shown("centre") && !shown("highlights") && shown("rmVig"), "no Fine Tune without a lens");
    check(!shown("lensType") && !shown("makerPhoto") && panel::look(v).settings.strength == 0, "lens off");
    check(isUntouched(panel::look(v).settings), "every part off");
}

uint16_t toHalf(float f) {              // ordinary values only
    uint32_t b; std::memcpy(&b, &f, 4);
    const int e = int((b >> 23) & 255) - 112;
    if (e <= 0) return 0;
    return uint16_t(((b >> 16) & 0x8000) | (uint32_t(e) << 10) | ((b >> 13) & 0x3FF));
}

// The Premiere route, on a picture stored its way, must give what the lens engine
// gives on the same picture stored the engine's way.
void testFrame(const std::shared_ptr<Backend>& b, bool half) {
    const std::string name = std::string(b->name()) + (half ? " 16-bit" : " 32-bit");
    const int w = 200, h = 112, stride = w + 9;
    std::vector<float> scene, unused;
    makeScene(scene, unused, w, h, w);
    for (size_t i = 3; i < scene.size(); i += 4) scene[i] = float(i % 11) / 10;
    std::vector<uint8_t> host(size_t(stride) * h * (half ? 8 : 16), 0x33);
    const int order[4] = {2, 1, 0, 3};
    auto put = [&](int x, int y, int c, float f) {
        const size_t i = (size_t(h - 1 - y) * stride + x) * 4 + size_t(order[c]);
        if (half) { const uint16_t v = toHalf(f); std::memcpy(&host[i * 2], &v, 2); }
        else std::memcpy(&host[i * 4], &f, 4);
    };
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 4; c++) put(x, y, c, scene[(size_t(y) * w + x) * 4 + c]);

    panel::Values v = panel::defaults();
    at(v, "blur") = 0;
    pick(v, "filter1", 1);
    const panel::Look l = panel::look(v);
    Buf src = b->alloc(host.size()), dst = b->alloc(host.size()), in = b->alloc(scene.size() * 4), out = b->alloc(scene.size() * 4);
    b->upload(src, host.data(), host.size());
    b->upload(dst, host.data(), host.size());
    b->upload(in, scene.data(), scene.size() * 4);
    std::vector<float> want(scene.size());
    {
        Workspace ws(b);
        renderLens(ws, *l.lens, l.settings, w, h, {in, w}, {out, w}, nullptr);
        b->download(want.data(), out, want.size() * 4);
    }
    renderFrame(b, l, w, h, {src, stride, half}, {dst, stride, half}, nullptr);
    std::vector<uint8_t> got(host.size());
    b->download(got.data(), dst, got.size());
    float worst = 0;
    bool padding = true;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < stride; x++)
            for (int c = 0; c < 4; c++) {
                const size_t i = (size_t(h - 1 - y) * stride + x) * 4 + size_t(order[c]), n = half ? 2 : 4;
                if (x >= w) { padding = padding && !std::memcmp(&got[i * n], &host[i * n], n); continue; }
                float f;
                if (half) {
                    uint16_t q; std::memcpy(&q, &got[i * 2], 2);
                    f = std::ldexp(float((q & 0x3FF) | (q & 0x7C00 ? 0x400 : 0)), std::max(1, (q >> 10) & 31) - 25) * (q & 0x8000 ? -1.f : 1.f);
                } else std::memcpy(&f, &got[i * 4], 4);
                worst = std::max(worst, std::fabs(f - want[(size_t(y) * w + x) * 4 + c]));
            }
    check(worst < (half ? 4e-3f : 1e-5f), name + " matches the engine, off by " + std::to_string(worst));
    check(padding, name + " leaves the row padding alone");
    for (Buf p : {src, dst, in, out}) b->release(p);
}

// Every control on screen changes the picture, and no value breaks it.
void testEveryControl() {
    const int W = 120, H = 68;
    std::vector<float> scene, depth, out(size_t(W) * H * 4);
    makeScene(scene, depth, W, H, W);
    Workspace ws(makeCpuBackend());
    DepthMap map{depth.data(), W, H, W};
    auto draw = [&](const panel::Values& v) {
        const panel::Look l = panel::look(v);
        renderLens(ws, *l.lens, l.settings, W, H, {scene.data(), W}, {out.data(), W}, &map);
        out.push_back(l.smoothing);                      // used by the host, not the engine
        std::vector<float> r = out;
        out.pop_back();
        return r;
    };
    panel::Values v = panel::defaults();
    auto choose = [&](const std::string& id, const std::string& part) {
        auto& o = controls()[size_t(indexOf(id))].options;
        for (size_t i = 0; i < o.size(); i++) if (o[i].find(part) != std::string::npos) { pick(v, id, double(i)); return; }
        check(false, part + " is in " + id);
    };
    pick(v, "addFilter", 1);
    choose("lensType", "Anamorphic");
    choose("filter1", "Star, 4"); choose("filter2", "Sunset"); choose("filter3", "Fog");
    pick(v, "diopter", 1); pick(v, "blur", 60); pick(v, "rmCa", 20); pick(v, "focus", 70);
    v[size_t(indexOf("focusPoint"))] = {0.2, 0.8};
    std::set<std::string> idle, used;
    for (int round = 0; round < 3; round++) {
        if (round == 1) { pick(v, "focusPick", 1); pick(v, "view", 1); }
        if (round == 2) { pick(v, "focusPick", 0); pick(v, "view", 0); choose("lensType", "Cinema"); }
        const auto show = panel::visible(v);
        const std::vector<float> base = draw(v);
        for (size_t i = 0; i < show.size(); i++) {
            const panel::Control& c = controls()[i];
            if (!show[i] || used.count(c.id) || c.type == panel::GROUP || c.type == panel::GROUP_END || c.type == panel::BUTTON || c.type == panel::ART) continue;
            bool any = false;
            const int tries = c.type == panel::MENU ? int(c.options.size()) : 2;
            for (int k = 0; k < tries; k++) {
                panel::Values w = v;
                w[i] = c.type == panel::MENU ? panel::Value{double(k), 0} : c.type == panel::POINT ? panel::Value{k ? 0.9 : 0.1, k ? 0.2 : 0.8} : panel::Value{k ? c.hi : c.lo, 0};
                panel::changed(w, int(i));
                const std::vector<float> now = draw(w);
                check(std::all_of(now.begin(), now.end(), [](float x) { return std::isfinite(x) && std::fabs(x) < 100; }), c.id + ": clean at try " + std::to_string(k));
                any = any || now != base;
            }
            if (any) { used.insert(c.id); idle.erase(c.id); } else idle.insert(c.id);
        }
    }
    std::string names;
    for (auto& n : idle) names += n + " ";
    check(names.empty(), "controls that change nothing: " + names);
    check(used.size() > 50, "most controls were tried: " + std::to_string(used.size()));
}

}  // namespace

int main() {
    testControls();
    testLenses();
    testEveryControl();
    testIris();
    testPanel();
    const auto cpu = makeCpuBackend();
    for (bool half : {false, true}) testFrame(cpu, half);
    GpuHost gpu;
    if (gpu.queue) for (bool half : {false, true}) testFrame(gpu.backend(), half);
    else std::printf("no graphics device, skipped\n");
    return report();
}
