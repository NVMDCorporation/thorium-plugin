// Loads the finished Premiere plugin and drives it the way Premiere would.
// usage: premiere_host_tests PLUGIN [depth]
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#ifdef __APPLE__
#include <MacTypes.h>
#endif

#include "AEConfig.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectSuites.h"
#include "AE_EffectUI.h"
#include "adobesdk/DrawbotSuite.h"
#include "AE_PluginData.h"
#include "PrSDKAESupport.h"
#include "SPBasic.h"

#include "dynlib.h"
#include "premiere_host.h"
#include "scene.h"

namespace {

using EffectMain = PF_Err (*)(PF_Cmd, PF_InData*, PF_OutData*, PF_ParamDef*[], PF_LayerDef*, void*);
using Register = A_Err (*)(PF_PluginDataPtr, PF_PluginDataCB2, SPBasicSuite*, const char*, const char*);

EffectMain gMain;
PF_InData gIn;
SPBasicSuite gBasic;
std::vector<PF_ParamDef> gParams;               // [0] is the picture
std::vector<std::vector<float>> gFrames;        // newest first
int gW, gH, gAcquired = 0, gCheckedOut = 0, gCheckouts = 0;
bool gFloat = false, gCleared = false, gSameFormat = false, gOldHost = false;
std::string gMatch;
PF_CustomEventFlags gEvents = 0;

// What the plugin draws in the panel.
struct Drawn { std::vector<DRAWBOT_PointF32> at; std::string text; };
std::vector<Drawn> gDrawn;
int gObjects = 0, gStates = 0, gSurfaceVersion = 2;
bool gText = true;

A_Err registered(PF_PluginDataPtr, const A_u_char* name, const A_u_char* match, const A_u_char* category, const A_u_char* entry,
                 A_long kind, A_long major, A_long, A_long, const A_u_char*) {
    auto s = [](const A_u_char* t) { return std::string(reinterpret_cast<const char*>(t)); };
    gMatch = s(match);
    check(s(name).size() && s(name).size() <= 31 && s(category).size() <= 31 && gMatch.size() <= 31, "names fit");
    check(s(entry) == "EffectMain" && kind == 'eFKT' && major == PF_AE_PLUG_IN_VERSION, "registration");
    return 0;
}

PF_LayerDef layer(std::vector<float>& p) {
    PF_LayerDef l;
    std::memset(&l, 0, sizeof l);
    l.data = reinterpret_cast<PF_PixelPtr>(p.data());
    l.width = gW; l.height = gH; l.rowbytes = gW * 16;
    return l;
}

SPAPI SPErr acquire(const char* name, int version, const void** out) {
    static PF_PixelFormatSuite1 formats;
    static PF_UtilitySuite4 util;
    static PF_ParamUtilsSuite3 ui;
    formats.ClearSupportedPixelFormats = [](PF_ProgPtr) -> PF_Err { gCleared = true; return 0; };
    formats.AddSupportedPixelFormat = [](PF_ProgPtr, PrPixelFormat f) -> PF_Err { gFloat = gCleared && f == PrPixelFormat_BGRA_4444_32f; return 0; };
    formats.GetPixelFormat = [](PF_EffectWorld*, PrPixelFormat* f) -> PF_Err { *f = PrPixelFormat_BGRA_4444_32f; return 0; };
    util.EffectWantsCheckedOutFramesToMatchRenderPixelFormat = [](PF_ProgPtr) -> PF_Err { gSameFormat = true; return 0; };
    ui.PF_UpdateParamUI = [](PF_ProgPtr, PF_ParamIndex i, const PF_ParamDef* d) -> PF_Err {
        check(i >= 1 && i < int(gParams.size()), "shown control exists");
        gParams[size_t(i)].ui_flags = d->ui_flags;
        return 0;
    };
    static PF_EffectCustomUISuite2 custom;
    static DRAWBOT_DrawbotSuite1 bot;
    static DRAWBOT_SupplierSuite1 make;
    static DRAWBOT_SurfaceSuite2 surface;
    static DRAWBOT_PathSuite1 path;
    using Path = std::vector<DRAWBOT_PointF32>;
    static Path points;
    custom.PF_GetDrawingReference = [](const PF_ContextH, DRAWBOT_DrawRef* r) -> PF_Err { *r = reinterpret_cast<DRAWBOT_DrawRef>(&points); return 0; };
    bot.GetSupplier = [](DRAWBOT_DrawRef, DRAWBOT_SupplierRef* r) -> SPErr { *r = reinterpret_cast<DRAWBOT_SupplierRef>(&points); return 0; };
    bot.GetSurface = [](DRAWBOT_DrawRef, DRAWBOT_SurfaceRef* r) -> SPErr { *r = reinterpret_cast<DRAWBOT_SurfaceRef>(&points); return 0; };
    make.NewPen = [](DRAWBOT_SupplierRef, const DRAWBOT_ColorRGBA*, float w, DRAWBOT_PenRef* r) -> SPErr { check(w > 0, "a line has a width"); gObjects++; *r = reinterpret_cast<DRAWBOT_PenRef>(&points); return 0; };
    make.NewBrush = [](DRAWBOT_SupplierRef, const DRAWBOT_ColorRGBA*, DRAWBOT_BrushRef* r) -> SPErr { gObjects++; *r = reinterpret_cast<DRAWBOT_BrushRef>(&points); return 0; };
    make.NewPath = [](DRAWBOT_SupplierRef, DRAWBOT_PathRef* r) -> SPErr { gObjects++; points.clear(); *r = reinterpret_cast<DRAWBOT_PathRef>(&points); return 0; };
    make.NewDefaultFont = [](DRAWBOT_SupplierRef, float, DRAWBOT_FontRef* r) -> SPErr { gObjects++; *r = reinterpret_cast<DRAWBOT_FontRef>(&points); return 0; };
    make.SupportsText = [](DRAWBOT_SupplierRef, DRAWBOT_Boolean* b) -> SPErr { *b = gText; return 0; };
    make.GetDefaultFontSize = [](DRAWBOT_SupplierRef, float* s) -> SPErr { *s = 11; return 0; };
    make.ReleaseObject = [](DRAWBOT_ObjectRef) -> SPErr { gObjects--; return 0; };
    path.MoveTo = path.LineTo = [](DRAWBOT_PathRef, float x, float y) -> SPErr { points.push_back({x, y}); return 0; };
    path.Close = [](DRAWBOT_PathRef) -> SPErr { return 0; };
    surface.PushStateStack = [](DRAWBOT_SurfaceRef) -> SPErr { gStates++; return 0; };
    surface.PopStateStack = [](DRAWBOT_SurfaceRef) -> SPErr { gStates--; return 0; };
    surface.SetAntiAliasPolicy = [](DRAWBOT_SurfaceRef, DRAWBOT_AntiAliasPolicy) -> SPErr { return 0; };
    surface.FillPath = [](DRAWBOT_SurfaceRef, DRAWBOT_BrushRef, DRAWBOT_PathRef, DRAWBOT_FillType) -> SPErr { gDrawn.push_back({points, ""}); return 0; };
    surface.StrokePath = [](DRAWBOT_SurfaceRef, DRAWBOT_PenRef, DRAWBOT_PathRef) -> SPErr { gDrawn.push_back({points, ""}); return 0; };
    surface.DrawString = [](DRAWBOT_SurfaceRef, DRAWBOT_BrushRef, DRAWBOT_FontRef, const DRAWBOT_UTF16Char* t, const DRAWBOT_PointF32* at, DRAWBOT_TextAlignment, DRAWBOT_TextTruncation, float) -> SPErr {
        std::string s;
        for (; *t; t++) s += char(*t);
        gDrawn.push_back({{*at}, s});
        return 0;
    };
    const std::string n = name;
    *out = nullptr;
    if (n == kPFEffectCustomUISuite && version == 2) *out = &custom;
    if (n == kDRAWBOT_DrawSuite && version == 1) *out = &bot;
    if (n == kDRAWBOT_SupplierSuite && version == 1) *out = &make;
    if (n == kDRAWBOT_SurfaceSuite && version == gSurfaceVersion) *out = &surface;
    if (n == kDRAWBOT_PathSuite && version == 1) *out = &path;
    if (n == kPFPixelFormatSuite && version == 1) *out = &formats;
    if (n == kPFUtilitySuite && version == 4 && !gOldHost) *out = &util;
    if (n == kPFParamUtilsSuite && version == 3) *out = &ui;
    if (!*out) return 1;
    gAcquired++;
    return 0;
}
SPAPI SPErr release(const char*, int) { gAcquired--; return 0; }

PF_Err send(PF_Cmd cmd, PF_LayerDef* output = nullptr, void* extra = nullptr) {
    PF_OutData out;
    std::memset(&out, 0, sizeof out);
    std::vector<PF_ParamDef*> p;
    for (auto& d : gParams) p.push_back(&d);
    const PF_Err e = gMain(cmd, &gIn, &out, p.data(), output, extra);
    check(gAcquired == 0, "every suite is handed back");
    check(gCheckedOut == 0, "every frame is handed back");
    if (cmd == PF_Cmd_GLOBAL_SETUP) check(out.out_flags & PF_OutFlag_WIDE_TIME_INPUT, "asks for other frames");
    if (cmd == PF_Cmd_PARAMS_SETUP) check(out.num_params == int(gParams.size()), "number of controls");
    return e;
}

PF_ParamDef& param(const std::string& id) { return gParams[size_t(panel::indexOf(id)) + 1]; }
bool shown(const std::string& id) { return !(param(id).ui_flags & PF_PUI_INVISIBLE); }
void touched(const std::string& id) {
    PF_UserChangedParamExtra x{};
    x.param_index = panel::indexOf(id) + 1;
    check(send(PF_Cmd_USER_CHANGED_PARAM, nullptr, &x) == 0, "change " + id);
    check(send(PF_Cmd_UPDATE_PARAMS_UI) == 0, "update panel");
}
void choose(const std::string& id, int entry) { param(id).u.pd.value = entry + 1; touched(id); }

// what the graphics side of the host would read from the project
std::vector<Saved> saved() {
    std::vector<Saved> out;
    for (size_t i = 0; i + 1 < gParams.size(); i++) {
        const PF_ParamDef& p = gParams[i + 1];
        Saved s{panel::controls()[i].type};
        if (p.param_type == PF_Param_FLOAT_SLIDER) s.x = p.u.fs_d.value;
        if (p.param_type == PF_Param_CHECKBOX) s.x = p.u.bd.value;
        if (p.param_type == PF_Param_POPUP) s.x = p.u.pd.value - 1;
        if (p.param_type == PF_Param_POINT) { s.x = p.u.td.x_value / 65536.0 / gW; s.y = p.u.td.y_value / 65536.0 / gH; }
        out.push_back(s);
    }
    return out;
}

std::vector<float> renderCpu() {
    std::vector<float> out(gFrames[0].size(), -1);
    const std::vector<float> before = gFrames[0];
    gParams[0].u.ld = layer(gFrames[0]);
    PF_LayerDef o = layer(out);
    check(send(PF_Cmd_RENDER, &o) == 0, "processor render");
    check(gFrames[0] == before, "the input is left alone");
    return out;
}
float difference(const std::vector<float>& a, const std::vector<float>& b, double* average = nullptr) {
    float worst = a.size() == b.size() && !a.empty() ? 0 : 1e9f;
    double sum = 0;
    if (worst == 0) for (size_t i = 0; i < a.size(); i++) { const float d = std::fabs(a[i] - b[i]); worst = std::isfinite(d) ? std::max(worst, d) : 1e9f; sum += d; }
    if (average) *average = sum / double(std::max<size_t>(1, a.size()));
    return worst;
}

void setup() {
    std::memset(&gIn, 0, sizeof gIn);
    gBasic.AcquireSuite = acquire;
    gBasic.ReleaseSuite = release;
    gIn.pica_basicP = &gBasic;
    gIn.appl_id = kAppID_Premiere;
    gIn.quality = PF_Quality_HI;
    gIn.time_step = 100; gIn.time_scale = 2500; gIn.current_time = 1000;
    gIn.inter.add_param = [](PF_ProgPtr, PF_ParamIndex at, PF_ParamDefPtr d) -> PF_Err {
        check(at == -1, "controls are added in order");
        if (gParams.empty()) gParams.resize(1);
        gParams.push_back(*d);
        return 0;
    };
    gIn.inter.register_ui = [](PF_ProgPtr, PF_CustomUIInfo* ui) -> PF_Err { gEvents = ui->events; return 0; };
    gIn.inter.checkout_param = [](PF_ProgPtr, PF_ParamIndex i, A_long t, A_long, A_u_long, PF_ParamDef* p) -> PF_Err {
        const size_t back = size_t((gIn.current_time - t) / gIn.time_step);
        check(i == 0 && t >= 0 && back < gFrames.size(), "earlier frame question");
        std::memset(p, 0, sizeof *p);
        p->u.ld = layer(gFrames[back]);
        gCheckedOut++; gCheckouts++;
        return 0;
    };
    gIn.inter.checkin_param = [](PF_ProgPtr, PF_ParamDef*) -> PF_Err { gCheckedOut--; return 0; };
}

void makeFrames(int w, int h) {
    gW = w; gH = h;
    gFrames.clear();
    for (int k = 0; k < 3; k++) {
        std::vector<float> p, unused;
        makeScene(p, unused, w, h, w);
        for (int y = 0; y < h / 2; y++) std::swap_ranges(p.begin() + y * w * 4, p.begin() + (y + 1) * w * 4, p.begin() + (h - 1 - y) * w * 4);
        for (size_t i = 0; i < p.size(); i += 4) std::swap(p[i], p[i + 2]);
        gFrames.push_back(p);
    }
    gIn.width = w; gIn.height = h;
    // stored as percentages, handed over as pixels
    for (auto id : {"focusPoint", "centre"}) { param(id).u.td.x_value = w * 32768; param(id).u.td.y_value = h * 32768; }
}

// The PiPL is what the host reads before it runs anything. Windows keeps the
// letters of its keys backwards.
void testPipl(void* lib, const std::string& path) {
    std::string data;
#ifdef _WIN32
    const HMODULE m = static_cast<HMODULE>(lib);
    const HRSRC r = FindResourceA(m, MAKEINTRESOURCEA(16000), "PiPL");
    check(r != nullptr, "has a PiPL");
    if (!r) return;
    data.assign(static_cast<const char*>(LockResource(LoadResource(m, r))), SizeofResource(m, r));
    const size_t start = 2;
    const char *kind = "MIB8dnik", *value = "TKFe", *entryKey = "MIB84668";
#else
    (void)lib;
    const size_t slash = path.rfind('/');
    std::ifstream in(path.substr(0, slash) + "/../Resources/" + path.substr(slash + 1) + ".rsrc", std::ios::binary);
    data.assign(std::istreambuf_iterator<char>(in), {});
    check(data.size() > 260, "has a PiPL");
    if (data.size() <= 260) return;
    check(data.find("PiPL", 256) != std::string::npos, "the resource is a PiPL");
    const size_t start = 256 + 4;
    const char *kind = "8BIMkind", *value = "eFKT", *entryKey = "8BIMma64";
#endif
    check(data.compare(start + 8, 8, kind) == 0 && data.compare(start + 24, 4, value) == 0, "the PiPL says effect");
    check(data.find(char(gMatch.size()) + gMatch) != std::string::npos, "the PiPL has the same match name");
    const size_t e = data.find(entryKey);
    check(e != std::string::npos && data.find("EffectMain", e) < e + 20, "the PiPL has the entry point");
}

void testParams() {
    std::set<int> ids;
    for (size_t i = 0; i + 1 < gParams.size(); i++) {
        const PF_ParamDef& p = gParams[i + 1];
        const panel::Control& c = panel::controls()[i];
        check(ids.insert(p.uu.id).second && p.uu.id == c.number, c.id + ": saved number");
        if (p.param_type == PF_Param_POPUP) {
            const std::string names = p.u.pd.u.PF_DEF_NAMESPTR;
            check(std::count(names.begin(), names.end(), '|') + 1 == p.u.pd.num_choices && p.u.pd.num_choices == int(c.options.size()), c.id + ": menu");
            check(p.u.pd.value >= 1 && p.u.pd.value <= p.u.pd.num_choices, c.id + ": menu start");
        }
    }
    check(shown("strength") && !shown("probe") && !shown("lensKey") && !shown("splitPos"), "what the panel starts with");
}

void testPanel() {
    const auto start = gParams;
    touched("next");
    int moved = 0, told = 0;
    for (size_t i = 0; i < gParams.size(); i++)
        if (gParams[i].param_type == PF_Param_POPUP) {
            moved += gParams[i].u.pd.value != start[i].u.pd.value;
            told += (gParams[i].uu.change_flags & PF_ChangeFlag_CHANGED_VALUE) != 0;
        }
    check(moved > 0, "Next Lens");
    check(told > 0, "the host is told");
    choose("lensType", 0);
    check(shown("makerCine") && !shown("makerPhoto"), "one maker menu at a time");
    choose("view", 1);
    check(shown("splitPos"), "split position");
    gParams = start;
    send(PF_Cmd_UPDATE_PARAMS_UI);
}

// The drawing of the filter order.
void testArt() {
    const auto start = gParams;
    check(gEvents == PF_CustomEFlag_EFFECT, "draws in the panel and nowhere else");
    const PF_ParamDef& art = param("filterArt");
    check(art.param_type == PF_Param_NO_DATA && (art.ui_flags & PF_PUI_CONTROL) && art.ui_width > 0 && art.ui_height > 0, "room for the drawing");
    PF_Context context;
    std::memset(&context, 0, sizeof context);
    context.w_type = PF_Window_EFFECT;
    PF_Context* c = &context;
    auto draw = [&](int wide, int high, PF_EffectArea area = PF_EA_CONTROL, PF_EventType type = PF_Event_DRAW, const char* id = "filterArt") {
        gDrawn.clear();
        PF_EventExtra e;
        std::memset(&e, 0, sizeof e);
        e.contextH = &c;
        e.e_type = type;
        e.effect_win.index = panel::indexOf(id) + 1;
        e.effect_win.area = area;
        e.effect_win.current_frame.left = 40; e.effect_win.current_frame.top = 30;
        e.effect_win.current_frame.right = 40 + wide; e.effect_win.current_frame.bottom = 30 + high;
        check(send(PF_Cmd_EVENT, nullptr, &e) == 0 && gObjects == 0 && gStates == 0, "drawing leaves nothing behind");
        bool inside = true;
        for (auto& d : gDrawn) for (auto& p : d.at) inside = inside && p.x >= 40 && p.y >= 30 && p.x <= 41 + wide && p.y <= 31 + high;
        check(inside, "the drawing stays in its place");
        return e.evt_out_flags;
    };
    auto names = [] { std::vector<std::string> t; for (auto& d : gDrawn) if (!d.text.empty()) t.push_back(d.text); return t; };
    draw(300, 170);
    check(gDrawn.empty() && !shown("filterArt"), "no filters, no drawing");
    choose("filter1", 3); choose("filter2", 9);
    check(shown("filterArt"), "it appears with a filter");
    check(draw(500, 170) == PF_EO_HANDLED_EVENT, "drawn");
    auto name = [](size_t entry) {                       // the menu says "Group: Name"
        const std::string& o = panel::controls()[size_t(panel::indexOf("filter1"))].options[entry];
        return o.substr(o.find(": ") + 2);
    };
    check(names() == std::vector<std::string>({name(3), name(9), "Lens"}), "the names, front one first: " + (names().empty() ? "none" : names()[0]) + ", not " + name(3));
    gSurfaceVersion = 1; draw(500, 170); check(!gDrawn.empty(), "an older Premiere"); gSurfaceVersion = 2;
    gText = false; draw(500, 170); check(!gDrawn.empty() && names().empty(), "without text"); gText = true;
    for (int w : {20, 120, 250, 300, 900}) for (int h : {20, 170}) { draw(w, h); check(!gDrawn.empty(), "any size"); }
    draw(300, 170, PF_EA_PARAM_TITLE); check(gDrawn.empty(), "not over the title");
    draw(300, 170, PF_EA_CONTROL, PF_Event_DO_CLICK); check(gDrawn.empty(), "a click draws nothing");
    draw(300, 170, PF_EA_CONTROL, PF_Event_DRAW, "strength"); check(gDrawn.empty(), "not in another control");
    param("useFilters").u.bd.value = 0; touched("useFilters");
    draw(300, 170); check(gDrawn.empty() && !shown("filterArt"), "filters off");
    gParams = start;
    send(PF_Cmd_UPDATE_PARAMS_UI);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: premiere_host_tests PLUGIN [depth]\n"); return 2; }
    const bool depth = argc > 2;
    void* lib = openLibrary(argv[1]);
    gMain = lib ? reinterpret_cast<EffectMain>(findSymbol(lib, "EffectMain")) : nullptr;
    auto reg = lib ? reinterpret_cast<Register>(findSymbol(lib, "PluginDataEntryFunction2")) : nullptr;
    void* gpuEntry = lib ? reinterpret_cast<void*>(findSymbol(lib, "xGPUFilterEntry")) : nullptr;
    check(gMain && reg && gpuEntry, "the plugin loads");
    if (!gMain || !reg || !gpuEntry) return report();
    setup();
    check(reg(nullptr, registered, &gBasic, "Premiere", "27") == 0, "registers");
    testPipl(lib, argv[1]);
    check(send(PF_Cmd_GLOBAL_SETUP) == 0 && gFloat && gSameFormat, "global setup");
    gOldHost = true;
    check(send(PF_Cmd_GLOBAL_SETUP) == 0, "global setup in an older version");
    gOldHost = false;
    gParams.clear();
    {
        PF_OutData out;
        std::memset(&out, 0, sizeof out);
        check(gMain(PF_Cmd_PARAMS_SETUP, &gIn, &out, nullptr, nullptr, nullptr) == 0, "controls setup");
        check(out.num_params == int(gParams.size()) && gParams.size() == panel::controls().size() + 1, "number of controls");
    }
    testParams();
    makeFrames(320, 180);
    testPanel();
    testArt();

    GpuHost device;
    std::vector<float> cpu;
    auto compare = [&](const std::string& what, float allowed, GpuRun run = GpuRun()) {
        cpu = renderCpu();
        if (!device.queue) return;
        run.saved = saved(); run.frames = gFrames; run.w = gW; run.h = gH;
#ifdef __APPLE__
        run.framework = 2;
#endif
        runGpu(gpuEntry, device, run);
        check(run.created, what + ": graphics instance");
        double average;
        const float worst = difference(run.out, cpu, &average);
        check(average < allowed && worst < 100 * allowed, what + ": graphics matches the processor, off by " + std::to_string(average) + ", at most " + std::to_string(worst));
    };
    if (!device.queue) std::printf("no graphics device, processor only\n");

    param("blur").u.fs_d.value = 0;
    compare("plain lens", 1e-4f);
    double moved;
    difference(cpu, gFrames[0], &moved);
    check(moved > 1e-3, "the lens does something");
    param("strength").u.fs_d.value = 0;
    compare("no lens", 1e-5f);
    check(difference(cpu, gFrames[0]) < 1e-3f, "strength 0 gives the picture back, right way up, off by " + std::to_string(difference(cpu, gFrames[0])));
    param("strength").u.fs_d.value = 100;
    GpuRun variant;
    variant.half = true;
    compare("16-bit", 2e-3f, variant);
    variant = GpuRun();
    variant.menusFrom = 0;
    choose("lensType", 2);
    choose("filter1", 3);
    compare("menus from 0", 1e-4f, variant);
    variant = GpuRun();
    variant.dropArt = true;
    compare("a host that does not count the drawing", 1e-4f, variant);
    compare("best", 1e-4f);
    const std::vector<float> best = cpu;
    gIn.quality = PF_Quality_LO;
    variant = GpuRun();
    variant.draft = true;
    compare("a host that asks for low quality", 1e-4f, variant);
    check(cpu == best, "still gets the best");
    gIn.quality = PF_Quality_HI;
    choose("pictureQuality", QUALITY_DRAFT);
    compare("draft", 1e-4f);
    check(cpu != best, "Draft is something else");
    choose("pictureQuality", QUALITY_BEST);
    if (device.queue) {
        for (int k = 0; k < 2; k++) {
            GpuRun run;
            run.saved = saved();
            (k ? run.dropGroups = true : run.framework = 3);
            runGpu(gpuEntry, device, run);
            check(!run.created, k ? "shifted controls go to the processor" : "DirectX goes to the processor");
        }
    }
    check(gCheckouts == 0, "no blur, no other frames");
    param("blur").u.fs_d.value = 60;
    compare("blur", depth ? 2e-3f : 1e-4f);
    if (depth) check(gCheckouts == kEarlierFrames, "earlier frames steady the depth map");
    double byBlur;
    const std::vector<float> with = cpu;
    param("blur").u.fs_d.value = 0;
    difference(renderCpu(), with, &byBlur);
    if (depth) check(byBlur > 1e-3, "the depth map blurs the background, by " + std::to_string(byBlur));

    // sizes that do not fit are an error, not a crash
    std::vector<float> small(size_t(gW) * gH * 4);
    PF_LayerDef o = layer(small);
    o.width--;
    gParams[0].u.ld = layer(gFrames[0]);
    check(send(PF_Cmd_RENDER, &o) != 0, "wrong size is refused");
    return report();
}
