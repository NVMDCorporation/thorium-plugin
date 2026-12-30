#include <algorithm>
#include <atomic>
#include <cmath>
#include <set>
#include <string>
#include <thread>

#include "controls.h"
#include "minihost.h"

#include "check.h"
#include "gpuhost.h"
#include "scene.h"

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool needDepth = argc > 2 && std::string(argv[2]) == "depth";
    MiniHost h(argv[1]);
    check(h.plugin != nullptr, "the plugin file loads");
    if (!h.plugin) return report();
    check(h.describe(), "describes itself");
    if (!h.context->params["lensType"]) { check(false, "no controls: " + h.lastMessage); return report(); }
    check(h.context->params.size() > 40, "controls are there");
    std::vector<std::string> makerMenus;
    for (auto& n : h.context->order) if (n.rfind("maker", 0) == 0) makerMenus.push_back(n);
    const std::vector<std::string> prefix = {"lensCine_", "lensPhoto_", "lensAnamorphic_", "lensAdapter_"};
    auto options = [&](const std::string& n) -> std::vector<std::string>& { return h.context->params[n]->props.m[kOfxParamPropChoiceOption].s; };
    size_t lensCount = 0;
    std::vector<std::string> setMenus;
    for (auto& n : h.context->order) if (n.rfind("lens", 0) == 0 && n.find('_') != std::string::npos) setMenus.push_back(n);
    for (auto& n : makerMenus) lensCount += options(n).size();
    for (auto& n : setMenus) lensCount += options(n).size() - 1;
    for (auto& n : makerMenus) check(options(n).size() <= 30, "a menu short enough to scan: " + n);
    for (auto& n : setMenus) check(options(n).size() <= 20, "a menu short enough to scan: " + n);
    check(lensCount >= 57, "every lens is in a menu: " + std::to_string(lensCount));
    auto entry = [&](const std::string& n, const std::string& part) { auto& o = options(n); for (size_t i = 0; i < o.size(); i++) if (o[i].rfind(part, 0) == 0) return int(i); check(false, part + " is in " + n); return 0; };
    for (auto& n : h.context->order) {
        auto& p = *h.context->params[n];
        check(n == "Controls" || !p.props.m[kOfxPropLabel].s.empty(), "has a label: " + n);
    }

    if (argc > 2 && std::string(argv[2]) == "controls") {
        // the panel as a list, for checking how it reads: name, type, group, open, default, options
        for (auto& n : h.context->order) {
            auto& p = *h.context->params[n];
            auto str = [&](const char* k) { auto& v = p.props.m[k].s; return v.empty() ? std::string() : v[0]; };
            auto num = [&](const char* k) { auto& v = p.props.m[k]; return !v.d.empty() ? v.d[0] : !v.i.empty() ? double(v.i[0]) : 0; };
            std::printf("%s\t%s\t%s\t%s\t%g\t%g\t%s\t", n.c_str(), p.type.c_str(), str(kOfxPropLabel).c_str(), str(kOfxParamPropParent).c_str(),
                        num(kOfxParamPropGroupOpen), num(kOfxParamPropDefault), str(kOfxParamPropHint).c_str());
            for (auto& o : p.props.m[kOfxParamPropChoiceOption].s) std::printf("%s;", o.c_str());
            std::printf("\n");
        }
        return 0;
    }

    const int W = 200, H = 112;
    std::vector<float> img, dep;
    makeScene(img, dep, W, H, W);
    Picture src, dst, depth;
    dst.data.assign(img.size(), -9);
    setPicture(src, img.data(), W, H, W * 16);
    setPicture(dst, dst.data.data(), W, H, W * 16);
    setPicture(depth, dep.data(), W, H, W * 16);
    h.fetch = [&](const std::string& n, double t) -> Picture* { return t < 0 ? nullptr : n == "Output" ? &dst : n == "Depth" ? &depth : &src; };

    auto e = h.create(W, H);
    check(e != nullptr, "makes an instance");
    if (!e) return report();

    auto diff = [&](const std::vector<float>& a, const std::vector<float>& b) { double d = 0; for (size_t i = 0; i < a.size(); i++) d += std::fabs(a[i] - b[i]); return d / a.size(); };
    check(h.render(*e, 5, W, H) == kOfxStatOK, "renders: " + h.lastMessage);
    check(diff(dst.data, img) > 0.005, "the picture changes");
    check(std::all_of(dst.data.begin(), dst.data.end(), [](float v) { return std::isfinite(v); }), "no broken pixels");
    std::vector<float> first = dst.data;
    h.changed(*e, "depthSource");
    std::string note = e->params["depthNote"]->sval;
    std::printf("depth status: %s\n", note.c_str());
    if (needDepth) check(note == "Built-in", "the built-in depth map is ready");
    check(h.render(*e, 0, W, H) == kOfxStatOK, "renders the first frame, where earlier frames do not exist");
    check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data == first, "the same frame always comes out the same");

    // connected depth
    e->params["depthSource"]->i = 1; e->clips["Depth"]->props.num(kOfxImageClipPropConnected, {1});
    h.changed(*e, "depthSource");
    check(e->params["depthNote"]->sval.find("connected") != std::string::npos, "status follows the source");
    check(h.render(*e, 5, W, H) == kOfxStatOK, "renders with a connected depth map");
    std::vector<float> withDepth = dst.data;

    // odd rows: bottom-up, and padded by a non-pixel amount
    {
        std::vector<float> flip(img.size());
        for (int y = 0; y < H; y++) std::copy(&img[size_t(y) * W * 4], &img[size_t(y) * W * 4] + W * 4, &flip[size_t(H - 1 - y) * W * 4]);
        setPicture(src, &flip[size_t(H - 1) * W * 4], W, H, -W * 16);
        check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data == withDepth, "bottom-up rows");
        const int rb = W * 16 + 4;
        std::vector<char> pad(size_t(rb) * H), out(size_t(rb) * H);
        for (int y = 0; y < H; y++) std::memcpy(&pad[size_t(y) * rb], &img[size_t(y) * W * 4], size_t(W) * 16);
        setPicture(src, pad.data(), W, H, rb); setPicture(dst, out.data(), W, H, rb);
        bool same = h.render(*e, 5, W, H) == kOfxStatOK;
        for (int y = 0; y < H; y++) same &= !std::memcmp(&out[size_t(y) * rb], &withDepth[size_t(y) * W * 4], size_t(W) * 16);
        check(same, "padded rows");
        setPicture(src, img.data(), W, H, W * 16); setPicture(dst, dst.data.data(), W, H, W * 16);
    }

    // identity
    check(!h.identity(*e, 5, W, H), "not skipped at full strength");
    e->params["strength"]->d[0] = 0;
    check(h.identity(*e, 5, W, H), "skipped at strength 0");
    check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data == img, "strength 0 through the host is bit-exact");
    e->params["filter1"]->i = 3; h.changed(*e, "filter1");
    check(!h.identity(*e, 5, W, H), "a filter works without any lens strength");
    e->params["filter1"]->i = 0; h.changed(*e, "filter1");
    e->params["strength"]->d[0] = 100;

    {   // every part can be left out
        h.render(*e, 5, W, H); const std::vector<float> all = dst.data;
        auto use = [&](const char* n, int v) { e->params[n]->i = v; h.changed(*e, n); };
        use("useBlur", 0); check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data != all, "without background blur");
        use("useBlur", 1); use("useLens", 0);
        check(h.identity(*e, 5, W, H), "without the lens nothing is left");
        e->params["filter10"]->i = 2; h.changed(*e, "filter10");
        check(!h.identity(*e, 5, W, H) && h.render(*e, 5, W, H) == kOfxStatOK && dst.data != img, "only a filter, in the last slot");
        use("useFilters", 0);
        check(h.identity(*e, 5, W, H), "every part off");
        e->params["filter10"]->i = 0; h.changed(*e, "filter10");
        use("useFilters", 1); use("useLens", 1);
        check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data == all, "and everything back on");
    }

    // lens buttons and saved projects
    // the four menus as text, to compare places
    auto place = [&](Effect& x) {
        std::string r;
        for (auto& q : x.order) {
            if (q != "lensType" && q.rfind("maker", 0) != 0 && q.rfind("lens", 0) != 0 && q.rfind("mm_", 0) != 0 && q.rfind("iris_", 0) != 0) continue;
            auto& p = *x.params[q];
            if (q == "lensId" || (!p.props.m[kOfxParamPropSecret].i.empty() && p.props.m[kOfxParamPropSecret].i[0])) continue;
            r += q + "=" + std::to_string(p.i) + " ";
        }
        return r;
    };
    auto idOf = [&](Effect& x) { auto& s = x.params["lensId"]->sval; return s.substr(s.find(':') + 1); };
    const std::string start = place(*e);
    check(e->params["lensType"]->i == 1 && start.find("makerPhoto=") != std::string::npos && start.find("lensPhoto_Soviet=0") != std::string::npos, "starts on a photo lens: " + start);
    h.changed(*e, "next");
    const std::string second = place(*e);
    check(second != start && !idOf(*e).empty(), "next lens: " + second);
    h.changed(*e, "previous");
    check(start.substr(0, start.find(" mm_")) == place(*e).substr(0, place(*e).find(" mm_")), "previous goes back: " + place(*e));
    {
        // every lens opens again from a saved project, and from one saved before there were manufacturers
        std::set<std::string> ids;
        int steps = 0;
        const std::string first = idOf(*e);
        do {
            h.changed(*e, "next"); steps++;
            const std::string id = idOf(*e);
            ids.insert(id);
            auto old = h.create(W, H, {}, {{"lensId", "0,3,1:" + id}});
            check(old && place(*old) == place(*e), "an old project finds its lens: " + id);
            if (old) h.destroy(std::move(old));
            auto same = h.create(W, H, {{"lensType", 0}, {"makerCine", 1}}, {{"lensId", "0,1,0,0,mm_gone:" + id}});
            check(same.get() != nullptr, "opens");
            if (same) h.destroy(std::move(same));
        } while (steps < 1000 && idOf(*e) != first);
        check(steps == int(lensCount) && ids.size() == lensCount, "next visits every lens once: " + std::to_string(steps) + " of " + std::to_string(lensCount));
        auto junk = h.create(W, H, {{"lensType", 77}, {"makerPhoto", 5000}}, {{"lensId", "garbage"}});
        check(junk && h.render(*junk, 5, W, H) == kOfxStatOK, "a damaged project still opens");
        if (junk) h.destroy(std::move(junk));
    }

    {   // a lens that waits for better data is in no menu, but projects that use one keep it
        auto f = h.create(W, H, {{"lensType", 2}, {"makerAnamorphic", 9}}, {{"lensId", "2,9,1,3,mm_gone:cseries"}});
        auto plain = h.create(W, H);
        check(f && plain && h.render(*plain, 5, W, H) == kOfxStatOK, "an old project with a hidden lens opens"); const std::vector<float> other = dst.data;
        check(h.render(*f, 5, W, H) == kOfxStatOK && dst.data != other && idOf(*f) == "cseries", "and still has it: " + idOf(*f));
        const std::vector<float> kept = dst.data;
        h.changed(*f, "strength");
        check(h.render(*f, 5, W, H) == kOfxStatOK && dst.data == kept && idOf(*f) == "cseries", "other controls leave it alone");
        f->params["makerAnamorphic"]->i = 0; h.changed(*f, "makerAnamorphic");
        check(idOf(*f) != "cseries" && h.render(*f, 5, W, H) == kOfxStatOK && dst.data != kept, "until another one is chosen: " + idOf(*f));
        h.destroy(std::move(plain)); h.destroy(std::move(f));
        for (auto& n : h.context->order) if (n.rfind("lens", 0) == 0 || n.rfind("maker", 0) == 0)
            if (h.context->params[n]->type == kOfxParamTypeChoice) for (auto& o : options(n)) check(o.find("C-Series") == std::string::npos, "not in a menu: " + o);
    }

    {   // focal lengths
        auto f = h.create(W, H);
        auto set = [&](const std::string& q, int v) { f->params[q]->i = v; h.changed(*f, q.c_str()); };
        auto shownFocal = [&] { std::string r; for (auto& q : f->order) if (q.rfind("mm_", 0) == 0 && !f->params[q]->props.m[kOfxParamPropSecret].i[0]) r += r.empty() ? q : "+" + q; return r; };
        auto nowId = [&] { auto& s = f->params["lensId"]->sval; return s.substr(s.find(':') + 1); };
        set("lensType", 0); set("makerCine", entry("makerCine", "Canon K35"));
        check(shownFocal() == "mm_18mm_24mm_35mm_55mm_85mm" && nowId() == "k35", "a set offers its own focal lengths: " + shownFocal() + " " + nowId());
        h.render(*f, 5, W, H); std::vector<float> normal = dst.data;
        set("mm_18mm_24mm_35mm_55mm_85mm", 4);
        check(nowId() == "k35@85" && h.render(*f, 5, W, H) == kOfxStatOK && dst.data != normal, "another focal length looks different");
        set("makerCine", entry("makerCine", "Zeiss")); set("lensCine_Zeiss", entry("lensCine_Zeiss", "Super Speed Mk III"));
        check(nowId() == "superspeed3@85", "switching sets keeps about the same focal length: " + nowId());
        set("lensType", 1); set("makerPhoto", entry("makerPhoto", "Pentax")); set("lensPhoto_Pentax", entry("lensPhoto_Pentax", "Super-Takumar"));
        check(nowId() == "takumar105" && shownFocal().find("50mmf14") != std::string::npos, "lenses of one name: " + nowId());
        set("makerPhoto", entry("makerPhoto", "Enna"));
        check(shownFocal().empty(), "no focal length menu for a single lens");
        set("lensType", 0); set("makerCine", entry("makerCine", "Canon K35")); set("mm_18mm_24mm_35mm_55mm_85mm", 0);
        auto g = h.create(W, H, {{"lensType", 0}, {"makerCine", f->params["makerCine"]->i}, {"mm_18mm_24mm_35mm_55mm_85mm", 0}}, {{"lensId", f->params["lensId"]->sval}});
        check(g && h.render(*f, 5, W, H) == kOfxStatOK, "renders"); std::vector<float> wide = dst.data;
        check(g && h.render(*g, 5, W, H) == kOfxStatOK && dst.data == wide, "a saved project comes back the same");
        h.destroy(std::move(g)); h.destroy(std::move(f));
    }

    {   // the aperture ring
        auto f = h.create(W, H);
        auto set = [&](const std::string& q, int v) { f->params[q]->i = v; h.changed(*f, q.c_str()); };
        auto ring = [&] { std::string r; for (auto& q : f->order) if (q.rfind("iris_", 0) == 0 && !f->params[q]->props.m[kOfxParamPropSecret].i[0]) r += r.empty() ? q : "+" + q; return r; };
        const std::string helios = ring();
        check(!helios.empty() && helios.find('+') == std::string::npos, "one aperture menu: " + helios);
        const auto marks = options(helios);
        check(marks.size() == 7 && marks[0] == "f/2 (wide open)" && marks[1] == "f/2.8" && marks[6] == "f/16", "the marks of the lens");
        h.render(*f, 5, W, H); std::vector<float> open = dst.data;
        set(helios, 3);
        check(h.render(*f, 5, W, H) == kOfxStatOK && dst.data != open, "f/5.6 looks different");
        std::vector<float> closed = dst.data;
        auto g = h.create(W, H, {{helios, 3}}, {{"lensId", f->params["lensId"]->sval}});
        check(g && h.render(*g, 5, W, H) == kOfxStatOK && dst.data == closed, "a saved aperture comes back");
        set("lensType", 0); set("makerCine", entry("makerCine", "Canon K35"));
        const std::string k35 = ring();
        check(k35 != helios && options(k35)[size_t(f->params[k35]->i)] == "T5.6", "another lens keeps the stop: " + k35);
        set(k35, 0);
        set("lensType", 1);
        check(f->params[ring()]->i == 0, "wide open stays wide open");
        h.destroy(std::move(g)); h.destroy(std::move(f));
    }

    {   // only controls that do something are visible
        auto f = h.create(W, H);
        auto seen = [&](const char* q) { auto& s = f->params[q]->props.m[kOfxParamPropSecret].i; return s.empty() || !s[0]; };
        auto set = [&](const char* q, int v) { f->params[q]->i = v; h.changed(*f, q); };
        int shown = 0;
        for (auto& m : makerMenus) shown += seen(m.c_str());
        for (auto& m : setMenus) shown += seen(m.c_str());
        check(shown == 2 && seen("makerPhoto") && seen("lensPhoto_Soviet"), "one manufacturer and one lens menu at a time");
        set("makerPhoto", entry("makerPhoto", "Canon"));
        check(f->params["lensId"]->sval.find(":fd55") != std::string::npos, "the first change of lens stays close to 58 mm: " + f->params["lensId"]->sval);
        set("lensType", 0); check(seen("makerCine") && !seen("makerPhoto") && !seen("lensPhoto_Soviet"), "lens menus follow the type");
        set("makerCine", entry("makerCine", "Zeiss")); check(seen("lensCine_Zeiss"), "and the manufacturer");
        check(!seen("splitPos"), "no split control in the normal view"); set("view", 1); check(seen("splitPos"), "split control in split view");
        check(seen("focus") && !seen("focusPoint"), "focus by distance"); set("focusPick", 1); check(!seen("focus") && seen("focusPoint"), "focus by point");
        check(!seen("filter1Strength") && !seen("starAngle") && !seen("gradPos") && !seen("diopterPos"), "filter controls wait for a filter");
        auto pick = [&](const std::string& part) { auto& o = options("filter1"); for (size_t i = 0; i < o.size(); i++) if (o[i].find(part) != std::string::npos) set("filter1", int(i)); };
        pick("Star, 4"); check(seen("filter1Strength") && seen("starAngle") && !seen("gradPos"), "star controls");
        pick("Sunset"); check(!seen("starAngle") && seen("gradPos"), "grad controls");
        set("diopter", 1); check(seen("diopterPos"), "diopter controls");
        check(seen("filter2") && !seen("filter3") && seen("addFilter") && !seen("removeFilter"), "two filters to start with");
        f->params["filter2"]->i = 1; h.changed(*f, "filter2");
        h.changed(*f, "addFilter"); check(seen("filter3") && !seen("filter4") && seen("removeFilter"), "Add Filter");
        for (int k = 0; k < 12; k++) h.changed(*f, "addFilter");
        check(seen("filter10") && !seen("addFilter"), "up to ten");
        f->params["filter10"]->i = 1; h.changed(*f, "filter10");
        h.changed(*f, "removeFilter"); check(!seen("filter10") && f->params["filter10"]->i == 0 && seen("filter9") && seen("addFilter"), "Remove Filter clears it");
        for (int k = 0; k < 12; k++) h.changed(*f, "removeFilter");
        check(seen("filter2") && f->params["filter2"]->i == 1 && !seen("filter3") && !seen("removeFilter"), "the first two stay");
        set("useFilters", 0); check(!seen("filter1") && !seen("filter1Strength") && !seen("diopterPos"), "filters off");
        set("useFilters", 1); check(seen("filter1") && seen("filter2Strength"), "filters on again");
        set("useLens", 0); check(!seen("lensType") && !seen("strength") && !seen("blur") && seen("filter1"), "lens off");
        set("useLens", 1); set("useBlur", 0); check(seen("lensType") && !seen("blur"), "blur off");
        check(!seen("mBokeh") && !seen("mSwirl") && !seen("focusRange") && !seen("diopter") && !seen("edgeClean") && seen("showDepth") && seen("mGlow"), "nothing about blur without blur");
        set("showDepth", 1); check(seen("focusRange") && seen("depthNear") && seen("showDepth"), "but the map can still be dialled in"); set("showDepth", 0); set("useBlur", 1);
        set("useLens", 0); check(!seen("mGlow") && !seen("centre") && !seen("highlights") && seen("rmVig"), "no Fine Tune without a lens"); set("useLens", 1);
        set("pictureQuality", 1); check(!seen("depthSmooth"), "drafts do not smooth"); set("pictureQuality", 0); check(seen("depthSmooth"), "the best quality does");
        set("lensType", 1); check(!seen("mStreak") && !seen("mSqueeze"), "no anamorphic controls on a round lens"); set("lensType", 2); check(seen("mStreak") && seen("mSqueeze"), "they come with an anamorphic");
        pick("Blue Streak"); check(seen("starLength") && !seen("starAngle"), "a streak filter has a length but no angle");
        set("depthSource", 2); check(!seen("focusPoint") && !seen("diopterPos") && !seen("depthNear") && !seen("showDepth"), "no focus controls without depth");
        set("depthSource", 0);

        // focus breathing follows Focus Distance, so it rests while the focus is a point in the viewer
        check(!seen("mBreathe"), "no breathing with a focus point"); set("focusPick", 0); check(seen("mBreathe") && seen("focus"), "breathing with a distance"); set("focusPick", 1);

        // flares by hand
        check(seen("flareMode") && seen("mStreak") && seen("streakLength") && seen("flareHue") && !seen("light1") && !seen("addLight"), "automatic flares have no lights to place");
        set("flareMode", 1); check(seen("light1") && seen("light1Kind") && seen("light1Streak") && !seen("light2") && seen("addLight") && seen("removeLight"), "manual starts with one light");
        h.changed(*f, "addLight"); check(seen("light2") && seen("light2Ghost") && !seen("light3"), "Add Light");
        for (int k = 0; k < 9; k++) h.changed(*f, "addLight");
        check(seen("light8") && !seen("addLight"), "up to eight");
        for (int k = 0; k < 6; k++) h.changed(*f, "removeLight");
        check(seen("light2") && !seen("light3") && seen("addLight"), "Remove Light");
        {
            check(h.overlay(*f, kOfxActionDescribe) != kOfxStatFailed && h.overlay(*f, kOfxActionCreateInstance) == kOfxStatOK, "handles for lights");
            auto &one = *f->params["light1"], &two = *f->params["light2"], &focus = *f->params["focusPoint"];
            const double fx = focus.d[0], fy = focus.d[1];
            check(h.overlay(*f, kOfxInteractActionPenDown, W * two.d[0], H * two.d[1]) == kOfxStatOK, "take the second light");
            h.overlay(*f, kOfxInteractActionPenMotion, W * 0.1, H * 0.9); h.overlay(*f, kOfxInteractActionPenUp);
            h.overlay(*f, kOfxActionDestroyInstance); f->interact.m.clear(); h.draws = true;
            h.overlay(*f, kOfxActionDescribe); h.overlay(*f, kOfxActionCreateInstance); h.drawn.clear();
            h.overlay(*f, kOfxInteractActionDraw);
            int red = 0, numbers = 0;
            for (auto& d : h.drawn) {
                red += d.text.empty() && d.points.size() == 2 && d.color.r > 0.9f && d.color.g < 0.2f && d.color.b < 0.2f;
                numbers += (d.text == "1" || d.text == "2") && d.color.r > 0.9f && d.color.g < 0.2f;
            }
            check(red == 8 && numbers == 2, "a red crosshair and a number for each light: " + std::to_string(red) + " " + std::to_string(numbers));
            h.draws = false;
            check(std::fabs(two.d[0] - 0.1) < 1e-6 && std::fabs(two.d[1] - 0.9) < 1e-6 && one.d[0] == 0.5 && focus.d[0] == fx && focus.d[1] == fy, "it moves, alone");
            h.overlay(*f, kOfxActionDestroyInstance);
        }
        {   // a light that moves: the crosshair goes along by itself, and Track leaves keyframes
            const int w = 480, hh = 270;
            std::vector<float> now(size_t(w) * hh * 4);
            Picture moving, out2;
            std::vector<float> result(now.size());
            setPicture(moving, now.data(), w, hh, w * 16); setPicture(out2, result.data(), w, hh, w * 16);
            int covered = -1;
            auto old = h.fetch;
            h.fetch = [&](const std::string& n, double t) -> Picture* {
                if (n == "Output") return &out2;
                if (t < 0 || t > 100) return nullptr;
                for (int y = 0; y < hh; y++) for (int x = 0; x < w; x++) {
                    const float k = int(t) == covered ? 0 : std::min(std::max(6 - std::hypot(x + 0.5f - float(60 + 3 * t), y + 0.5f - 150), 0.0f), 1.0f);
                    for (size_t c = 0; c < 4; c++) now[(size_t(y) * w + size_t(x)) * 4 + c] = c == 3 ? 1 : 0.1f + 0.9f * k;
                }
                return &moving;
            };
            auto g = h.create(w, hh, {{"lensType", 2}}, {});
            auto put = [&](const std::string& q, int v) { g->params[q]->i = v; h.changed(*g, q.c_str()); };
            put("useBlur", 0); put("flareMode", 1); g->params["mDist"]->d[0] = 0; g->params["mBreathe"]->d[0] = 0;
            auto& one = *g->params["light1"];
            one.d[0] = 80.0 / w; one.d[1] = 150.0 / hh;
            g->interact.m.clear(); h.draws = true;
            h.overlay(*g, kOfxActionDescribe); h.overlay(*g, kOfxActionCreateInstance);
            auto cross = [&](float& strength) {        // the middle of the crosshair, from its four lines
                h.drawn.clear(); h.overlay(*g, kOfxInteractActionDraw);
                double x = 0, y = 0; int n = 0;
                for (auto& d : h.drawn) if (d.text.empty() && d.points.size() == 2 && d.color.r > 0.9f && d.color.g < 0.2f) { for (auto& q : d.points) { x += q.x; y += q.y; n++; } strength = d.color.a; }
                return OfxPointD{x / std::max(n, 1), y / std::max(n, 1)};
            };
            float strength = 0;
            check(h.render(*g, 0, w, hh) == kOfxStatOK, "renders a moving light");
            OfxPointD at = cross(strength);
            check(std::hypot(at.x - 60, at.y - 150) < 2 && strength == 1, "the crosshair sits on the light: " + std::to_string(at.x) + " " + std::to_string(at.y));
            const std::vector<float> lit = result;
            covered = 0; h.render(*g, 0, w, hh); cross(strength);
            check(strength < 1 && result != lit, "and is paler while the light is covered");
            covered = 21;
            h.changed(*g, "light1Track");
            const std::string note = g->params["trackNote"]->sval;
            check(one.keys.size() >= 2 && one.keys.size() < 12 && one.keys.begin()->first == 0 && one.keys.rbegin()->first == 100, "Track leaves keyframes: " + note);
            check(note.find("101 frames") != std::string::npos && note.find("covered in 1") != std::string::npos, "and says what it did: " + note);
            if (one.keys.size() >= 2) check(std::fabs(one.keys.rbegin()->second.first * w - 360) < 2, "to where the light is at the end: " + std::to_string(one.keys.rbegin()->second.first * w));
            one.keys.clear(); one.d[0] = 0.9; one.d[1] = 0.1; g->params["light1Reach"]->d[0] = 10; h.changed(*g, "light1Track");
            check(one.keys.empty() && g->params["trackNote"]->sval.find("no light under the crosshair") != std::string::npos, "nothing to track: " + g->params["trackNote"]->sval);
            h.fetch = [&](const std::string& n, double) -> Picture* { return n == "Output" ? &out2 : nullptr; };
            h.changed(*g, "light1Track");
            check(g->params["trackNote"]->sval.find("no frames") != std::string::npos, "a host that keeps its frames: " + g->params["trackNote"]->sval);
            h.fetch = old; h.draws = false;
            h.overlay(*g, kOfxActionDestroyInstance);
            h.destroy(std::move(g));
        }
        {   // the switch hides everything about flares and keeps the lights
            set("light1Kind", LIGHT_ALWAYS); set("view", VIEW_FLARES); h.render(*f, 5, W, H);
            const std::vector<float> with = dst.data;
            set("useFlares", 0); check(h.render(*f, 5, W, H) == kOfxStatOK && dst.data != with, "flares off");
            const std::vector<float> without = dst.data;
            set("useFlares", 1); f->params["mStreak"]->d[0] = f->params["mGhost"]->d[0] = 0; h.render(*f, 5, W, H);
            check(dst.data == without, "all of them");
            set("useFlares", 0); f->params["mStreak"]->d[0] = f->params["mGhost"]->d[0] = 100;
            check(seen("useFlares") && !seen("flareMode") && !seen("light1") && !seen("light1Track") && !seen("mStreak") && !seen("mGhost") && !seen("flareHue") && !seen("addLight"), "only the switch is left");
            set("useFlares", 1); check(h.render(*f, 5, W, H) == kOfxStatOK && dst.data == with && seen("light2") && seen("mStreak"), "and back on, with the lights where they were");
            set("light1Kind", LIGHT_PICTURE); set("view", 0);
        }
        set("flareMode", 0); check(!seen("light1") && !seen("removeLight"), "back to automatic");

        // dragging in the viewer
        check(h.overlay(*f, kOfxActionDescribe) != kOfxStatFailed && h.overlay(*f, kOfxActionCreateInstance) == kOfxStatOK, "viewer handles");
        check(h.overlay(*f, kOfxInteractActionPenMotion, 10, 10) == kOfxStatReplyDefault, "moving without a click does nothing");
        set("view", 0); set("useBlur", 0);
        check(h.overlay(*f, kOfxInteractActionPenDown, W * 0.25, H * 0.75) == kOfxStatReplyDefault && f->params["focusPoint"]->d[0] == 0.5, "no focus to click while nothing is blurred");
        set("useBlur", 1); set("view", 1);
        check(h.overlay(*f, kOfxInteractActionPenDown, W * 0.25, H * 0.75) == kOfxStatOK, "click to focus");
        auto& fp = *f->params["focusPoint"];
        check(std::fabs(fp.d[0] - 0.25) < 1e-6 && std::fabs(fp.d[1] - 0.75) < 1e-6, "focus goes where clicked");
        h.overlay(*f, kOfxInteractActionPenMotion, W * 9, -50);
        check(fp.d[0] == 1 && fp.d[1] == 0, "a drag stays inside the picture");
        h.overlay(*f, kOfxInteractActionPenUp);
        h.overlay(*f, kOfxInteractActionPenDown, W * 0.5, H * 0.2); h.overlay(*f, kOfxInteractActionPenMotion, W * 0.8, H * 0.2);
        check(std::fabs(f->params["splitPos"]->d[0] - 80) < 1e-6, "drag the split line");
        h.overlay(*f, kOfxInteractActionPenUp);
        check(h.overlay(*f, kOfxInteractActionDraw) != kOfxStatFailed, "drawing without a viewer is harmless");
        check(h.overlay(*f, kOfxActionDestroyInstance) == kOfxStatOK, "handles close");

        // the filter order, over the viewer and in words
        auto word = [&] { return f->params["filterOrder"]->sval; };
        f->interact.m.clear();
        h.draws = true;
        check(h.overlay(*f, kOfxActionDescribe) != kOfxStatFailed && h.overlay(*f, kOfxActionCreateInstance) == kOfxStatOK, "a host that draws for the plugin");
        auto draw = [&] { h.drawn.clear(); check(h.overlay(*f, kOfxInteractActionDraw) != kOfxStatFailed, "draws"); };
        auto texts = [&] { std::vector<std::string> t; for (auto& d : h.drawn) if (!d.text.empty()) t.push_back(d.text); return t; };
        set("view", 0); set("depthSource", 2);
        for (int k = 1; k <= 10; k++) f->params["filter" + std::to_string(k)]->i = 0;
        auto choose = [&](const char* q, const std::string& part) { auto& o = options(q); for (size_t i = 0; i < o.size(); i++) if (o[i].find(part) != std::string::npos) set(q, int(i)); };
        h.changed(*f, "filter1");
        check(!seen("filterOrder") && !seen("showOrder"), "no filters, no order");
        draw(); check(h.drawn.empty(), "and nothing to draw");
        choose("filter1", "Sunset Grad"); choose("filter2", "Star, 4");
        check(word() == "Front > Sunset Grad > Star, 4 Points > Lens" && seen("filterOrder") && seen("showOrder"), "the order in words: " + word());
        h.zoom = 0.1; draw();
        check(texts() == std::vector<std::string>({"Sunset Grad", "Star, 4 Points", "Lens"}), "the names, front one first");
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        for (auto& d : h.drawn) for (auto& p : d.points) { x0 = std::min(x0, p.x); x1 = std::max(x1, p.x); y0 = std::min(y0, p.y); y1 = std::max(y1, p.y); }
        check(x0 >= 0 && y0 >= 0 && x1 <= W && y1 <= H && x0 < W * 0.2 && y0 < H * 0.2, "bottom left, inside the picture");
        const std::vector<float> shownPicture = (h.render(*f, 5, W, H), dst.data);
        set("showOrder", 0); draw(); check(h.drawn.empty(), "the switch hides it");
        check(h.render(*f, 5, W, H) == kOfxStatOK && dst.data == shownPicture, "it is never part of the picture");
        set("showOrder", 1); set("useFilters", 0); draw(); check(h.drawn.empty(), "no order with the filters off");
        set("useFilters", 1); set("depthSource", 0); set("focusPick", 1); set("view", 1); h.zoom = 1; draw();
        check(!h.drawn.empty(), "the handles are drawn the same way");
        h.overlay(*f, kOfxActionDestroyInstance);
        h.draws = false;
        h.destroy(std::move(f));
    }

    {   // filters
        size_t nf = h.context->params["filter1"]->props.m[kOfxParamPropChoiceOption].s.size();
        check(nf >= 31, "every filter is in the menu, plus None");
        h.render(*e, 5, W, H); std::vector<float> none = dst.data;
        e->params["filter2"]->i = int(nf) - 1; h.changed(*e, "filter2");
        check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data != none, "a filter changes the picture");
        e->params["strength"]->d[0] = 0;
        check(!h.identity(*e, 5, W, H), "a filter works with the lens off");
        e->params["strength"]->d[0] = 100;
        e->params["filter2"]->i = 0; h.changed(*e, "filter2");
        check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data == none, "None removes it");
        std::string fid = "2:fog";
        auto old = h.create(W, H, {{"filter1", 2}}, {{"filter1Id", fid}});
        check(old && old->params["filter1"]->i != 2 && old->params["filter1Id"]->sval.find(":fog") != std::string::npos, "an old project finds its filter");
        h.destroy(std::move(old));
    }

    {   // every control that is on screen changes the picture, at both ends of its range
        auto f = h.create(W, H, {}, {{"lensId", "0,0,0:technovision"}});
        f->clips["Depth"]->props.num(kOfxImageClipPropConnected, {1});
        auto set = [&](const std::string& q, int v) { f->params[q]->i = v; h.changed(*f, q.c_str()); };
        auto choose = [&](const std::string& q, const std::string& part) { auto& o = options(q); for (size_t i = 0; i < o.size(); i++) if (o[i].find(part) != std::string::npos) { set(q, int(i)); return; } check(false, "no " + part); };
        set("depthSource", 1); set("diopter", 1); set("addFilter", 0);
        choose("filter1", "Star, 4"); choose("filter2", "Sunset"); choose("filter3", "Fog");
        set("flareMode", FLARES_BOTH); h.changed(*f, "addLight");
        set("light1Kind", LIGHT_ALWAYS); set("light2Kind", LIGHT_ALWAYS);
        f->params["blur"]->d[0] = 60; f->params["rmCa"]->d[0] = 20;
        f->params["focusPoint"]->d[0] = 0.2; f->params["focusPoint"]->d[1] = 0.8; f->params["focus"]->d[0] = 70;
        std::set<std::string> left;
        for (auto& q : f->order) {
            auto& t = f->params[q]->type;
            if ((t == kOfxParamTypeDouble || t == kOfxParamTypeChoice || t == kOfxParamTypeBoolean || t == kOfxParamTypeDouble2D) && q != "pictureQuality" && q != "showOrder") left.insert(q);
        }
        auto seen = [&](const std::string& q) { auto& v = f->params[q]->props.m[kOfxParamPropSecret].i; return v.empty() || !v[0]; };
        for (int round = 0; round < 4; round++) {
            if (round == 1) { set("focusPick", 1); set("view", 1); }
            if (round == 2) { set("view", 0); if (!needDepth) break; set("depthSource", 0); }
            if (round == 3) { set("focusPick", 0); }
            // an earlier frame that differs, for flicker smoothing
            std::vector<float> was = img;
            for (size_t i = 0; i < was.size(); i++) if (i % 4 < 3) was[i] *= 0.6f + 0.4f * float((i / 4 % size_t(W)) > size_t(W) / 2);
            Picture before; setPicture(before, was.data(), W, H, W * 16);
            auto fetch = h.fetch;
            h.fetch = [&](const std::string& n, double t) -> Picture* { return n == "Source" && t < 5 ? &before : fetch(n, t); };
            check(h.render(*f, 5, W, H) == kOfxStatOK, "renders");
            const std::vector<float> base = dst.data;
            for (auto& q : std::set<std::string>(left)) {
                auto& p = *f->params[q];
                if (!seen(q)) continue;
                const double d0 = p.d[0], d1 = p.d[1]; const int i0 = p.i;
                const std::string note = f->params["lensId"]->sval;
                std::map<std::string, int> ints; for (auto& x : f->params) ints[x.first] = x.second->i;
                bool any = false; double most = 0;
                const int tries = p.type == kOfxParamTypeChoice ? int(options(q).size()) : 2;
                for (int k = 0; k < tries; k++) {
                    if (p.type == kOfxParamTypeChoice) p.i = k;
                    else if (p.type == kOfxParamTypeBoolean) p.i = k;
                    else if (p.type == kOfxParamTypeDouble2D) { p.d[0] = k ? 0.9 : 0.1; p.d[1] = k ? 0.2 : 0.8; }
                    else p.d[0] = p.props.m[k ? kOfxParamPropMax : kOfxParamPropMin].d[0];
                    h.changed(*f, q.c_str());
                    const bool ok = h.render(*f, 5, W, H) == kOfxStatOK;
                    bool good = ok;
                    for (float x : dst.data) good = good && std::isfinite(x);
                    check(good, q + " at try " + std::to_string(k) + ": " + h.lastMessage);
                    any = any || dst.data != base; most = std::max(most, diff(dst.data, base));
                }
                p.d[0] = d0; p.d[1] = d1; p.i = i0;
                for (auto& x : ints) f->params[x.first]->i = x.second;
                f->params["lensId"]->sval = note;
                h.changed(*f, "useLens");
                if (any) left.erase(q);
                if (any && most < 1e-3) std::printf("weak: %s %g\n", q.c_str(), most);
                check(h.render(*f, 5, W, H) == kOfxStatOK && dst.data == base, "and back again: " + q);
            }
            h.fetch = fetch;
        }
        std::string idle;
        for (auto& q : left) if (q.rfind("lens", 0) != 0 && q.rfind("maker", 0) != 0 && q.rfind("mm_", 0) != 0 && q.rfind("iris_", 0) != 0 && (needDepth || q != "depthSmooth") && !(q.rfind("filter", 0) == 0 && q != "filter1" && q != "filter1Strength") && !(q.rfind("light", 0) == 0 && (q[5] > '2' || q.substr(6) == "Reach"))) idle += q + " ";
        check(idle.empty(), "controls that change nothing: " + idle);
        h.destroy(std::move(f));
    }
    {   // every lens and every filter, full and draft, on the processor and the graphics card
        auto f = h.create(W, H);
        f->clips["Depth"]->props.num(kOfxImageClipPropConnected, {1});
        f->params["depthSource"]->i = 1; h.changed(*f, "depthSource");
        GpuHost gpu;
        const size_t bytes = img.size() * 4;
        auto a = gpu.queue ? gpu.make(img.data(), bytes) : nullptr, b = gpu.queue ? gpu.make(nullptr, bytes) : nullptr, d = gpu.queue ? gpu.make(dep.data(), bytes) : nullptr;
        Picture ga, gb, gd;
        if (gpu.queue) { setPicture(ga, a, W, H, W * 16); setPicture(gb, b, W, H, W * 16); setPicture(gd, d, W, H, W * 16); }
        auto fetch = h.fetch;
        std::set<std::vector<float>> looks;
        double worst = 0; std::string at;
        auto tryIt = [&](const std::string& what) {
            for (int draft = 1; draft >= 0; draft--) {
                f->params["pictureQuality"]->i = draft;
                bool ok = h.render(*f, 5, W, H) == kOfxStatOK;
                for (float x : dst.data) ok = ok && std::isfinite(x) && std::fabs(x) < 100;
                check(ok, what + (draft ? " draft" : " full"));
            }
            check(looks.insert(dst.data).second, what + " has a look of its own");
            if (!gpu.queue) return;
            h.fetch = [&](const std::string& n, double) -> Picture* { return n == "Output" ? &gb : n == "Depth" ? &gd : &ga; };
            std::vector<float> g(img.size());
            check(h.render(*f, 5, W, H, gpu.queue) == kOfxStatOK, what + " on the graphics card");
            gpu.get(g.data(), b, bytes);
            h.fetch = fetch;
            const double m = diff(g, dst.data);
            if (m > worst) { worst = m; at = what; }
        };
        const std::string first = idOf(*f);
        for (size_t i = 0; i < lensCount; i++) { h.changed(*f, "next"); tryIt(idOf(*f)); }
        const int nf = int(options("filter1").size());
        for (int i = 1; i < nf; i++) { f->params["filter1"]->i = i; h.changed(*f, "filter1"); tryIt(options("filter1")[size_t(i)]); }
        check(worst < 1e-3, "processor and graphics card agree on every lens and filter: " + std::to_string(worst) + " at " + at);
        std::printf("%d looks, largest difference %g (%s)\n", int(looks.size()), worst, at.c_str());
        h.destroy(std::move(f));
    }

    // every view, encoding and quality
    for (int v = 0; v < 6; v++) { e->params["view"]->i = v; check(h.render(*e, 5, W, H) == kOfxStatOK, "view " + std::to_string(v)); }
    e->params["view"]->i = 0;
    for (int t = 0; t < 10; t++) { e->params["footage"]->i = t; check(h.render(*e, 5, W, H) == kOfxStatOK, "footage " + std::to_string(t)); }
    e->params["footage"]->i = 1;
    check(h.render(*e, 5, W, H) == kOfxStatOK, "full");
    std::vector<float> full = dst.data;
    // Only the user's choice counts: nothing a host says may put a draft in an export.
    check(h.render(*e, 5, W, H, nullptr, true) == kOfxStatOK && dst.data == full, "the best while playing");
    h.scale = 0.5;
    check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data == full, "the best at a reduced playback resolution");
    h.scale = 1;
    e->params["pictureQuality"]->i = 1;
    check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data != full, "Draft when asked for");
    e->params["pictureQuality"]->i = 0;
    check(h.render(*e, 5, W, H) == kOfxStatOK && dst.data == full, "and back to the best");
    const auto row = [&](const char* id) { return std::find(e->order.begin(), e->order.end(), id) - e->order.begin(); };
    const bool inARow = row("qualityNote") == row("pictureQuality") + 1 && row("qualityNote") < row("useLens");
    check(e->params["qualityNote"]->sval == "WILL AFFECT FINAL RENDER QUALITY" && inARow, "the warning about Draft is at the top");
    {
        auto old = h.create(W, H, {{"quality", 2}});
        check(old && old->params["pictureQuality"]->i == 0, "an older project opens on the best");
        h.destroy(std::move(old));
    }

    // several renders at once
    {
        std::vector<std::thread> t;
        std::vector<int> ok(4, 0);
        for (int i = 0; i < 4; i++) t.emplace_back([&, i] { for (int k = 0; k < 3; k++) ok[size_t(i)] += h.render(*e, 5, W, H) == kOfxStatOK; });
        for (auto& x : t) x.join();
        check(ok == std::vector<int>(4, 3), "parallel renders");
    }
    {   // and straight after opening a project, before anything else has touched the effect
        std::atomic<int> bad{0};
        for (int k = 0; k < 30; k++) {
            auto fresh = h.create(W, H, {{"pictureQuality", 1}});
            fresh->params["blur"]->d[0] = 0;
            std::vector<std::thread> t;
            for (int i = 0; i < 6; i++) t.emplace_back([&] { bad += h.identity(*fresh, 5, W, H); });
            for (auto& x : t) x.join();
            h.destroy(std::move(fresh));
        }
        check(bad == 0, "a new effect used on several threads at once");
    }

    GpuHost cl;
    if (cl.queue) {
        size_t bytes = img.size() * 4;
        auto a = cl.make(img.data(), bytes), b = cl.make(nullptr, bytes), d = cl.make(dep.data(), bytes);
        setPicture(src, a, W, H, W * 16); setPicture(dst, b, W, H, W * 16); setPicture(depth, d, W, H, W * 16);
        check(h.render(*e, 5, W, H, cl.queue) == kOfxStatOK, "renders on the graphics card: " + h.lastMessage);
        std::vector<float> g(img.size());
        cl.get(g.data(), b, bytes);
        double m = diff(g, full);
        check(m < 1e-4, "graphics card matches: " + std::to_string(m));
        e->params["depthSource"]->i = 0;
        check(h.render(*e, 5, W, H, cl.queue) == kOfxStatOK, "graphics card with built-in depth: " + h.lastMessage);
        setPicture(src, img.data(), W, H, W * 16); setPicture(dst, dst.data.data(), W, H, W * 16);
    }
    {   // the panel of the Premiere version: the same controls, and the same picture from the same settings
        using namespace panel;
        const std::set<std::string> own = {"depthSource", "depthInvert", "depthSmooth", "showOrder"};      // differ on purpose
        std::vector<std::string> both;
        std::string missing, unlike;
        std::string section, elsewhere;
        std::map<std::string, std::string> sectionOf;
        for (auto& c : controls()) {
            if (c.type == GROUP) section = c.id;
            else if (c.type == GROUP_END) section.clear();
            else sectionOf[c.id] = section;
        }
        for (auto& n : h.context->order) {
            auto& p = *h.context->params[n];
            if (p.type != kOfxParamTypeDouble && p.type != kOfxParamTypeChoice && p.type != kOfxParamTypeBoolean && p.type != kOfxParamTypeDouble2D) continue;
            const int i = indexOf(n);
            if (i < 0) { if (!own.count(n)) missing += n + " "; continue; }
            if (n != "depthSource") both.push_back(n);
            auto& parent = p.props.m[kOfxParamPropParent].s;
            if (sectionOf[n] != (parent.empty() ? "" : parent[0])) elsewhere += n + " ";
            const Control& c = controls()[size_t(i)];
            auto& def = p.props.m[kOfxParamPropDefault];
            if (n != "centre" && std::fabs((def.d.empty() ? double(def.i[0]) : def.d[0]) - c.def) > 1e-9) unlike += n + " starts differently, ";
            if (c.type == SLIDER && (p.props.m[kOfxParamPropMin].d[0] != c.lo || p.props.m[kOfxParamPropMax].d[0] != c.hi)) unlike += n + " has another range, ";
            if (c.type == MENU && p.props.m[kOfxParamPropChoiceOption].s.size() != c.options.size() && n != "depthSource") unlike += n + " has another menu, ";
        }
        for (auto& c : controls())
            if ((c.type == SLIDER || c.type == MENU || c.type == CHECK || c.type == panel::POINT) && !h.context->params.count(c.id)) missing += c.id + " ";
        check(elsewhere.empty(), "both panels have the same sections, not so: " + elsewhere);
        check(missing.empty(), "controls only one version has: " + missing);
        check(unlike.empty(), "controls that differ: " + unlike);

        h.fetch = [&](const std::string& n, double) -> Picture* { return n == "Output" ? &dst : n == "Depth" ? &depth : &src; };
        setPicture(depth, dep.data(), W, H, W * 16);
        Workspace ws(makeCpuBackend());
        DepthMap map{dep.data(), W, H, W};
        std::vector<float> theirs(img.size());
        unsigned seed = 7;
        auto random = [&](unsigned n) { seed = seed * 1664525u + 1013904223u; return (seed >> 12) % n; };
        double worst = 0;
        std::string where, seenBy;
        for (int round = 0; round < 60; round++) {
            auto f = h.create(W, H);
            f->clips["Depth"]->props.num(kOfxImageClipPropConnected, {1});
            Values v = defaults();
            const bool off = round % 6 == 5;
            f->params["depthSource"]->i = off ? 2 : 1; h.changed(*f, "depthSource");
            v[size_t(indexOf("depthSource"))].x = off;
            // the order they were touched in counts, as every lens menu moves the others
            for (int k = 0; k < 45; k++) {
                const std::string& n = both[random(unsigned(both.size()))];
                const int i = indexOf(n);
                const Control& c = controls()[size_t(i)];
                auto& p = *f->params[n];
                if ((n == "useLens" || n == "useFilters" || n == "useBlur" || n == "view" || n == "showDepth") && random(3)) continue;
                if (c.type == SLIDER) p.d[0] = v[size_t(i)].x = c.lo + (c.hi - c.lo) * random(21) / 20;
                else if (c.type == panel::POINT) {
                    for (int a = 0; a < 2; a++) {
                        const double at = random(9) / 8.0;
                        (a ? v[size_t(i)].y : v[size_t(i)].x) = at;
                        p.d[a] = n == "centre" ? at - 0.5 : at;
                    }
                } else p.i = int(v[size_t(i)].x = c.type == CHECK ? random(2) : random(unsigned(c.options.size())));
                h.changed(*f, n.c_str());
                changed(v, i);
            }
            const Look l = look(v);
            renderLens(ws, *l.lens, l.settings, W, H, {img.data(), W}, {theirs.data(), W}, l.depth ? &map : nullptr);
            check(h.render(*f, 5, W, H) == kOfxStatOK, "renders round " + std::to_string(round));
            double most = 0;
            for (size_t i = 0; i < theirs.size(); i++) if (i % 4 < 3) most = std::max(most, double(std::fabs(theirs[i] - dst.data[i])));
            if (most > worst) { worst = most; where = "round " + std::to_string(round) + " with " + l.lens->id; }
            const std::vector<bool> show = visible(v);
            for (auto& n : both) {
                auto& s = f->params[n]->props.m[kOfxParamPropSecret].i;
                if (!own.count(n) && (s.empty() || !s[0]) != show[size_t(indexOf(n))]) seenBy += n + " ";
            }
            h.destroy(std::move(f));
        }
        check(worst < 1e-5, "both versions make the same picture, off by " + std::to_string(worst) + " in " + where);
        check(seenBy.empty(), "both panels show the same controls, not so: " + seenBy.substr(0, 400));
    }
    // failure is reported, not a crash
    Picture small; setPicture(small, img.data(), W / 2, H, W * 16);
    h.fetch = [&](const std::string& c, double) -> Picture* { return c == "Output" ? &dst : &small; };
    check(h.render(*e, 5, W, H) != kOfxStatOK, "mismatched sizes are refused");
    h.fetch = [&](const std::string&, double) -> Picture* { return nullptr; };
    check(h.render(*e, 5, W, H) != kOfxStatOK, "missing input fails cleanly");
    check(h.fetched == 0, "every fetched picture is released");
    h.destroy(std::move(e));
    for (auto& p : h.problems) check(false, p);
    return report();
}
