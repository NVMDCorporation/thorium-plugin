// The Premiere effect: registration, control panel, and rendering on the
// processor when there is no usable graphics card. Premiere learns about it from
// the PiPL resource (pipl.py) or from PluginDataEntryFunction2: both say the same.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>
#ifdef __APPLE__
#include <MacTypes.h>
#endif

#include "AEConfig.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectSuites.h"
#include "AE_EffectUI.h"
#include "adobesdk/DrawbotSuite.h"
#include "AE_Macros.h"
#include "AE_PluginData.h"
#include "PrSDKAESupport.h"
#include "SPBasic.h"

#include "depth.h"
#include "dynlib.h"
#include "frame.h"
#include "plugin.h"
#include "product.h"

namespace {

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
    const size_t a = p.rfind('/');                              // .../Thorium/Thorium.aex
    return a == std::string::npos ? "." : p.substr(0, a) + "/Resources";
#else
    Dl_info info;
    if (dladdr(reinterpret_cast<void*>(&resourceFolder), &info) && info.dli_fname) p = info.dli_fname;
    const size_t a = p.rfind('/');                              // .../Contents/MacOS/Thorium
    const size_t b = a == std::string::npos || a == 0 ? a : p.rfind('/', a - 1);
    return b == std::string::npos ? "." : p.substr(0, b) + "/Resources";
#endif
}

// A set of the host's functions, handed back when it goes out of scope.
template <class T> class Suite {
public:
    Suite(PF_InData* in, const char* name, int version) : basic_(in->pica_basicP), name_(name), version_(version) {
        const void* p = nullptr;
        if (basic_ && !basic_->AcquireSuite(name, version, &p)) suite_ = static_cast<const T*>(p);
    }
    ~Suite() { if (suite_) basic_->ReleaseSuite(name_, version_); }
    Suite(const Suite&) = delete;
    Suite& operator=(const Suite&) = delete;
    explicit operator bool() const { return suite_ != nullptr; }
    const T* operator->() const { return suite_; }

private:
    SPBasicSuite* basic_;
    const char* name_;
    int version_;
    const T* suite_ = nullptr;
};

constexpr PF_OutFlags kFlags = PF_OutFlag_WIDE_TIME_INPUT | PF_OutFlag_SEND_UPDATE_PARAMS_UI | PF_OutFlag_CUSTOM_UI;
constexpr PF_OutFlags2 kFlags2 = PF_OutFlag2_PARAM_GROUP_START_COLLAPSED_FLAG;
constexpr A_u_long kVersion = PF_VERSION(VERSION_MAJOR, VERSION_MINOR, 0, PF_Stage_RELEASE, 1);
// the PiPL is written with these numbers, see CMakeLists.txt
static_assert(kFlags == PIPL_FLAGS && kFlags2 == PIPL_FLAGS2 && kVersion == PIPL_VERSION, "the PiPL says something else");
static_assert(PF_AE_PLUG_IN_VERSION == PIPL_API_MAJOR && PF_AE_PLUG_IN_SUBVERS == PIPL_API_MINOR, "the PiPL names another SDK");

PF_Err globalSetup(PF_InData* in, PF_OutData* out) {
    out->my_version = kVersion;
    out->out_flags = kFlags;
    out->out_flags2 = kFlags2;
    if (in->appl_id != kAppID_Premiere) return PF_Err_NONE;
    Suite<PF_PixelFormatSuite1> formats(in, kPFPixelFormatSuite, kPFPixelFormatSuiteVersion1);
    if (!formats) return PF_Err_INTERNAL_STRUCT_DAMAGED;
    formats->ClearSupportedPixelFormats(in->effect_ref);
    formats->AddSupportedPixelFormat(in->effect_ref, PrPixelFormat_BGRA_4444_32f);
    Suite<PF_UtilitySuite4> util(in, kPFUtilitySuite, kPFUtilitySuiteVersion4);
    if (util) util->EffectWantsCheckedOutFramesToMatchRenderPixelFormat(in->effect_ref);
    return PF_Err_NONE;
}

// Menu entries as the host wants them. It keeps the pointers.
const std::vector<std::string>& menuTexts() {
    static const std::vector<std::string> all = [] {
        std::vector<std::string> v;
        for (auto& c : panel::controls()) {
            std::string s;
            for (auto& o : c.options) s += (s.empty() ? "" : "|") + o;
            v.push_back(s);
        }
        return v;
    }();
    return all;
}

PF_Err paramsSetup(PF_InData* in, PF_OutData* out) {
    auto& list = panel::controls();
    const std::vector<bool> show = panel::visible(panel::defaults());
    for (size_t i = 0; i < list.size(); i++) {
        const panel::Control& c = list[i];
        PF_ParamDef d;
        std::memset(&d, 0, sizeof d);
        std::strncpy(d.PF_DEF_NAME, c.label.c_str(), sizeof d.PF_DEF_NAME - 1);
        d.uu.id = c.number;
        if (!c.animates) d.flags |= PF_ParamFlag_CANNOT_TIME_VARY;
        if (c.reacts) d.flags |= PF_ParamFlag_SUPERVISE;
        if (!show[i]) d.ui_flags |= PF_PUI_INVISIBLE;
        switch (c.type) {
        case panel::HIDDEN:
        case panel::SLIDER:
            d.param_type = PF_Param_FLOAT_SLIDER;
            d.u.fs_d.valid_min = d.u.fs_d.slider_min = PF_FpShort(c.lo);
            d.u.fs_d.valid_max = d.u.fs_d.slider_max = PF_FpShort(c.hi);
            d.u.fs_d.value = c.def;
            d.u.fs_d.dephault = PF_FpShort(c.def);
            d.u.fs_d.precision = c.type == panel::HIDDEN ? PF_Precision_INTEGER : PF_Precision_TENTHS;
            break;
        case panel::CHECK:
            d.param_type = PF_Param_CHECKBOX;
            d.u.bd.value = d.u.bd.dephault = c.def > 0.5;
            d.u.bd.u.PF_DEF_NAMEPTR = "";
            break;
        case panel::PROBE:
        case panel::MENU:
            d.param_type = PF_Param_POPUP;
            d.u.pd.num_choices = A_short(c.options.size());
            d.u.pd.value = d.u.pd.dephault = A_short(c.def + 1);
            d.u.pd.u.PF_DEF_NAMESPTR = menuTexts()[i].c_str();
            break;
        case panel::BUTTON:
            d.param_type = PF_Param_BUTTON;
            d.u.button_d.u.PF_DEF_NAMESPTR = c.label.c_str();
            d.PF_DEF_NAME[0] = 0;
            break;
        case panel::POINT:
            d.param_type = PF_Param_POINT;
            d.u.td.x_value = d.u.td.x_dephault = PF_Fixed(c.def * 100 * 65536);
            d.u.td.y_value = d.u.td.y_dephault = PF_Fixed((1 - c.def) * 100 * 65536);
            break;
        case panel::GROUP:
            d.param_type = PF_Param_GROUP_START;
            if (c.closed) d.flags |= PF_ParamFlag_START_COLLAPSED;
            break;
        case panel::ART:
            d.param_type = PF_Param_NO_DATA;
            d.ui_flags |= PF_PUI_CONTROL;
            d.ui_width = 300;
            d.ui_height = 170;
            break;
        case panel::GROUP_END:
            d.param_type = PF_Param_GROUP_END;
            break;
        }
        const PF_Err e = in->inter.add_param(in->effect_ref, -1, &d);
        if (e) return e;
    }
    PF_CustomUIInfo ui;
    std::memset(&ui, 0, sizeof ui);
    ui.events = PF_CustomEFlag_EFFECT;                          // drawing in the panel, nothing over the picture
    if (const PF_Err e = in->inter.register_ui(in->effect_ref, &ui)) return e;
    out->num_params = A_long(list.size()) + 1;                  // the picture comes first
    return PF_Err_NONE;
}

// w and h are the size of the picture the points refer to.
panel::Values read(PF_ParamDef* const* params, int w, int h) {
    auto& list = panel::controls();
    panel::Values v = panel::defaults();
    for (size_t i = 0; i < list.size(); i++) {
        const PF_ParamDef& p = *params[i + 1];
        switch (list[i].type) {
        case panel::HIDDEN:
        case panel::SLIDER: v[i].x = p.u.fs_d.value; break;
        case panel::CHECK: v[i].x = p.u.bd.value ? 1 : 0; break;
        case panel::MENU: v[i].x = p.u.pd.value - 1; break;
        case panel::POINT:
            if (w > 0 && h > 0) v[i] = {p.u.td.x_value / 65536.0 / w, 1 - p.u.td.y_value / 65536.0 / h};
            break;
        default: break;
        }
    }
    return v;
}

PF_Err userChanged(PF_OutData* out, PF_ParamDef* params[], const PF_UserChangedParamExtra* extra) {
    const int index = int(extra->param_index) - 1;
    if (index < 0 || index >= int(panel::controls().size())) return PF_Err_NONE;
    panel::Values v = read(params, 0, 0);
    for (int i : panel::changed(v, index)) {
        PF_ParamDef& p = *params[i + 1];
        if (panel::controls()[size_t(i)].type == panel::MENU) p.u.pd.value = PF_ParamValue(std::lround(v[size_t(i)].x) + 1);
        else p.u.fs_d.value = v[size_t(i)].x;
        p.uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
    }
    out->out_flags |= PF_OutFlag_REFRESH_UI;
    return PF_Err_NONE;
}

// Showing and hiding is done only here: Premiere 25 can ignore it while it
// reports a changed control.
PF_Err updateUi(PF_InData* in, PF_ParamDef* params[]) {
    Suite<PF_ParamUtilsSuite3> ui(in, kPFParamUtilsSuite, kPFParamUtilsSuiteVersion3);
    if (!ui) return PF_Err_NONE;
    const std::vector<bool> show = panel::visible(read(params, 0, 0));
    for (size_t i = 0; i < show.size(); i++) {
        PF_ParamDef d = *params[i + 1];
        const auto flags = show[i] ? d.ui_flags & ~PF_PUI_INVISIBLE : d.ui_flags | PF_PUI_INVISIBLE;
        if (flags == d.ui_flags) continue;
        d.ui_flags = flags;
        const PF_Err e = ui->PF_UpdateParamUI(in->effect_ref, PF_ParamIndex(i + 1), &d);
        if (e) return e;
    }
    return PF_Err_NONE;
}

// Draws the filters in their order. The host asks whenever the panel changes.
PF_Err drawArt(PF_InData* in, PF_ParamDef* params[], PF_EventExtra* e) {
    if (e->e_type != PF_Event_DRAW || !e->contextH || (*e->contextH)->w_type != PF_Window_EFFECT || e->effect_win.area != PF_EA_CONTROL ||
        e->effect_win.index != panel::indexOf("filterArt") + 1 || !params) return PF_Err_NONE;
    Suite<PF_EffectCustomUISuite2> ui(in, kPFEffectCustomUISuite, kPFEffectCustomUISuiteVersion2), older(in, kPFEffectCustomUISuite, 1);
    Suite<DRAWBOT_DrawbotSuite1> bot(in, kDRAWBOT_DrawSuite, kDRAWBOT_DrawSuite_Version1);
    Suite<DRAWBOT_SupplierSuite1> make(in, kDRAWBOT_SupplierSuite, kDRAWBOT_SupplierSuite_Version1);
    Suite<DRAWBOT_SurfaceSuite2> on2(in, kDRAWBOT_SurfaceSuite, kDRAWBOT_SurfaceSuite_Version2), on1(in, kDRAWBOT_SurfaceSuite, kDRAWBOT_SurfaceSuite_Version1);
    Suite<DRAWBOT_PathSuite1> path(in, kDRAWBOT_PathSuite, kDRAWBOT_PathSuite_Version1);
    if (!(ui || older) || !bot || !make || !(on2 || on1) || !path) return PF_Err_NONE;
    auto& on = on2 ? on2 : on1;
    DRAWBOT_DrawRef ref = nullptr;
    DRAWBOT_SupplierRef supplier = nullptr;
    DRAWBOT_SurfaceRef surface = nullptr;
    if ((ui ? ui : older)->PF_GetDrawingReference(e->contextH, &ref) || !ref || bot->GetSupplier(ref, &supplier) || bot->GetSurface(ref, &surface)) return PF_Err_NONE;

    const auto& area = e->effect_win.current_frame;
    const float left = float(area.left) + 0.5f, top = float(area.top) + 0.5f, wide = float(area.right - area.left), high = float(area.bottom - area.top);
    float size = 0;
    DRAWBOT_Boolean writes = false;
    make->SupportsText(supplier, &writes);
    if (!writes || make->GetDefaultFontSize(supplier, &size)) size = 0;
    const Drawing d = drawFilters(panel::order(read(params, 0, 0)), wide, 0.56f * size, 1.35f * size);
    if (d.shapes.empty()) return PF_Err_NONE;
    const float scale = std::min({1.0f, wide / d.w, high / d.h});
    DRAWBOT_FontRef font = nullptr;
    if (size > 0) make->NewDefaultFont(supplier, size * scale, &font);
    on->PushStateStack(surface);
    on->SetAntiAliasPolicy(surface, kDRAWBOT_AntiAliasPolicy_High);
    auto release = [&](void* o) { if (o) make->ReleaseObject(static_cast<DRAWBOT_ObjectRef>(o)); };
    for (auto& s : d.shapes) {
        const DRAWBOT_ColorRGBA c = {s.rgba[0], s.rgba[1], s.rgba[2], s.rgba[3]};
        auto X = [&](size_t i) { return left + s.x[i] * scale; };
        auto Y = [&](size_t i) { return top + s.y[i] * scale; };
        DRAWBOT_BrushRef brush = nullptr;
        DRAWBOT_PenRef pen = nullptr;
        DRAWBOT_PathRef p = nullptr;
        if (s.kind == Shape::TEXT) {
            if (font && !make->NewBrush(supplier, &c, &brush) && brush) {
                std::vector<DRAWBOT_UTF16Char> text(s.text.begin(), s.text.end());      // the names are plain letters
                text.push_back(0);
                const DRAWBOT_PointF32 at = {X(0), Y(0)};
                on->DrawString(surface, brush, font, text.data(), &at, kDRAWBOT_TextAlignment_Center, kDRAWBOT_TextTruncation_None, 0);
            }
        } else if (!make->NewPath(supplier, &p) && p) {
            path->MoveTo(p, X(0), Y(0));
            for (size_t i = 1; i < s.x.size(); i++) path->LineTo(p, X(i), Y(i));
            if (s.kind == Shape::FILL) {
                path->Close(p);
                if (!make->NewBrush(supplier, &c, &brush) && brush) on->FillPath(surface, brush, p, kDRAWBOT_FillType_Default);
            } else if (!make->NewPen(supplier, &c, s.width * scale, &pen) && pen) on->StrokePath(surface, pen, p);
        }
        release(p); release(pen); release(brush);
    }
    release(font);
    on->PopStateStack(surface);
    e->evt_out_flags = PF_EO_HANDLED_EVENT;
    return PF_Err_NONE;
}

HostPicture picture(const PF_LayerDef& l) {
    if (!l.data || l.rowbytes % 16) throw std::runtime_error("unexpected picture layout");
    return {l.data, int(l.rowbytes) / 16, false};
}

// Frames from before the current one, checked out until this goes away.
class EarlierFrames {
public:
    EarlierFrames(PF_InData* in, int w, int h) : in_(in), w_(w), h_(h) {}
    ~EarlierFrames() { for (auto& p : held_) in_->inter.checkin_param(in_->effect_ref, &p); }
    EarlierFrames(const EarlierFrames&) = delete;
    EarlierFrames& operator=(const EarlierFrames&) = delete;
    bool get(int back, HostPicture& out) {
        const A_long t = in_->current_time - back * in_->time_step;
        if (t < 0) return false;
        PF_ParamDef p;
        std::memset(&p, 0, sizeof p);
        if (in_->inter.checkout_param(in_->effect_ref, 0, t, in_->time_step, in_->time_scale, &p)) return false;
        held_.push_back(p);
        const PF_LayerDef& l = p.u.ld;
        Suite<PF_PixelFormatSuite1> formats(in_, kPFPixelFormatSuite, kPFPixelFormatSuiteVersion1);
        PrPixelFormat f = PrPixelFormat_Invalid;
        if (!l.data || l.width != w_ || l.height != h_ || !formats) return false;
        if (formats->GetPixelFormat(const_cast<PF_LayerDef*>(&l), &f) || f != PrPixelFormat_BGRA_4444_32f) return false;
        out = picture(l);
        return true;
    }

private:
    PF_InData* in_;
    int w_, h_;
    std::vector<PF_ParamDef> held_;
};

PF_Err render(PF_InData* in, PF_ParamDef* params[], PF_LayerDef* output) {
    if (in->appl_id != kAppID_Premiere) return PF_Err_BAD_CALLBACK_PARAM;
    PF_LayerDef& src = params[0]->u.ld;
    const int w = int(output->width), h = int(output->height);
    if (w <= 0 || h <= 0) return PF_Err_NONE;
    if (src.width != w || src.height != h) throw std::runtime_error("the input and output sizes differ");
    Suite<PF_PixelFormatSuite1> formats(in, kPFPixelFormatSuite, kPFPixelFormatSuiteVersion1);
    PrPixelFormat a = PrPixelFormat_Invalid, b = PrPixelFormat_Invalid;
    if (!formats || formats->GetPixelFormat(&src, &a) || formats->GetPixelFormat(output, &b) ||
        a != PrPixelFormat_BGRA_4444_32f || b != a) throw std::runtime_error("unexpected pixel format");
    static const std::shared_ptr<Backend> cpu = makeCpuBackend();
    EarlierFrames before(in, w, h);
    renderFrame(cpu, panel::look(read(params, w, h)), w, h, picture(src), picture(*output),
                [&](int back, HostPicture& p) { return before.get(back, p); });
    return PF_Err_NONE;
}

}  // namespace

void prepareFolders() {
    static std::once_flag once;
    std::call_once(once, [] {
        const std::string f = resourceFolder();
        panel::setFolder(f);
        depth::setFolder(f);
    });
}

PLUGIN_EXPORT A_Err PluginDataEntryFunction2(PF_PluginDataPtr ptr, PF_PluginDataCB2 callback, SPBasicSuite*, const char*, const char*) {
    auto s = [](const char* t) { return reinterpret_cast<const A_u_char*>(t); };
    return callback(ptr, s(PRODUCT_NAME), s(MATCH_NAME), s(PRODUCT_MAKER), s("EffectMain"), 'eFKT', PF_AE_PLUG_IN_VERSION,
                    PF_AE_PLUG_IN_SUBVERS, 8, s(""));          // 8 is what Adobe's samples pass
}

PLUGIN_EXPORT PF_Err EffectMain(PF_Cmd cmd, PF_InData* in, PF_OutData* out, PF_ParamDef* params[], PF_LayerDef* output, void* extra) {
    try {
        prepareFolders();
        switch (cmd) {
        case PF_Cmd_ABOUT:
            std::snprintf(out->return_msg, sizeof out->return_msg, "%s %d.%d\r%s\r%s", PRODUCT_NAME, VERSION_MAJOR, VERSION_MINOR,
                          "Vintage lenses, anamorphics and cinema filters.", LENS_NOTE);
            return PF_Err_NONE;
        case PF_Cmd_GLOBAL_SETUP: return globalSetup(in, out);
        case PF_Cmd_GLOBAL_SETDOWN: depth::finish(); return PF_Err_NONE;
        case PF_Cmd_PARAMS_SETUP: return paramsSetup(in, out);
        case PF_Cmd_USER_CHANGED_PARAM: return userChanged(out, params, static_cast<const PF_UserChangedParamExtra*>(extra));
        case PF_Cmd_UPDATE_PARAMS_UI: return updateUi(in, params);
        case PF_Cmd_EVENT: return drawArt(in, params, static_cast<PF_EventExtra*>(extra));
        case PF_Cmd_RENDER: return render(in, params, output);
        default: return PF_Err_NONE;
        }
    } catch (const std::bad_alloc&) {
        return PF_Err_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        report(e.what());
        return PF_Err_INTERNAL_STRUCT_DAMAGED;
    }
}
