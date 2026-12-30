#pragma once
// The smallest OpenFX host that can run the real plugin file: enough suites to
// describe it, make an instance, change controls and render frames.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "dynlib.h"
#include "ofxDrawSuite.h"
#include "ofxGPURender.h"
#include "ofxImageEffect.h"
#include "ofxInteract.h"
#include "ofxMemory.h"
#include "ofxMessage.h"
#include "ofxMultiThread.h"

struct Prop { std::vector<std::string> s; std::vector<double> d; std::vector<int> i; std::vector<void*> p; };
struct Props {
    std::map<std::string, Prop> m;
    OfxPropertySetHandle h() { return reinterpret_cast<OfxPropertySetHandle>(this); }
    void str(const char* n, std::initializer_list<std::string> v) { m[n].s = v; }
    void num(const char* n, std::initializer_list<int> v) { m[n].i = v; }
    void dbl(const char* n, std::initializer_list<double> v) { m[n].d = v; }
    void ptr(const char* n, void* v) { m[n].p = {v}; }
};
struct Param { Props props; std::string type, name, sval; double d[2] = {0, 0}; int i = 0; std::map<double, std::pair<double, double>> keys; };
struct Picture { Props props; std::vector<float> data; };
struct Clip { Props props; std::string name; bool connected = false; };
struct Effect {
    Props props, paramProps, interact;
    std::map<std::string, std::unique_ptr<Param>> params;
    std::vector<std::string> order;
    std::map<std::string, std::unique_ptr<Clip>> clips;
};

struct MiniHost {
    static MiniHost*& self() { static MiniHost* h = nullptr; return h; }
    OfxHost host{};
    Props hostProps;
    OfxPlugin* plugin = nullptr;
    std::unique_ptr<Effect> desc = std::make_unique<Effect>(), context = std::make_unique<Effect>();
    std::string lastMessage;
    std::vector<std::string> problems;      // calls the plugin made that a real host would reject
    // gives the picture for a clip at a time, or null
    std::function<Picture*(const std::string&, double)> fetch;
    int fetched = 0;
    bool newMessages = false;
    std::mutex lock;

    explicit MiniHost(const char* file) {
        self() = this;
        hostProps.str(kOfxPropName, {"MiniHost"}); hostProps.str(kOfxPropLabel, {"MiniHost"});
        hostProps.str(kOfxPropType, {kOfxTypeImageEffectHost});
        hostProps.num(kOfxPropAPIVersion, {1, 4}); hostProps.num(kOfxPropVersion, {1, 0, 0}); hostProps.str(kOfxPropVersionLabel, {"1"});
        for (const char* n : {kOfxImageEffectHostPropIsBackground, kOfxImageEffectPropSupportsOverlays, kOfxImageEffectPropSupportsMultiResolution,
                              kOfxImageEffectPropSupportsTiles, kOfxImageEffectPropSupportsMultipleClipDepths, kOfxImageEffectPropSupportsMultipleClipPARs,
                              kOfxImageEffectPropSetableFrameRate, kOfxImageEffectPropSetableFielding, kOfxParamHostPropSupportsCustomInteract,
                              kOfxParamHostPropSupportsCustomAnimation})
            hostProps.num(n, {0});
        hostProps.num(kOfxImageEffectPropTemporalClipAccess, {1}); hostProps.num(kOfxImageEffectPropSupportsOverlays, {1});
        hostProps.num(kOfxParamHostPropSupportsStringAnimation, {0}); hostProps.num(kOfxParamHostPropSupportsChoiceAnimation, {0});
        hostProps.num(kOfxParamHostPropSupportsBooleanAnimation, {1});
        hostProps.num(kOfxParamHostPropMaxParameters, {-1}); hostProps.num(kOfxParamHostPropMaxPages, {0});
        hostProps.num(kOfxParamHostPropPageRowColumnCount, {0, 0});
        hostProps.str(kOfxImageEffectPropSupportedComponents, {kOfxImageComponentRGBA});
        hostProps.str(kOfxImageEffectPropSupportedContexts, {kOfxImageEffectContextFilter, kOfxImageEffectContextGeneral});
        hostProps.str(kOfxImageEffectPropSupportedPixelDepths, {kOfxBitDepthFloat});
        hostProps.str(kOfxImageEffectPropOpenCLRenderSupported, {"true"});
        hostProps.str(kOfxImageEffectPropCudaRenderSupported, {"true"});
        hostProps.str(kOfxImageEffectPropCudaStreamSupported, {"true"});
        hostProps.str(kOfxImageEffectPropMetalRenderSupported, {"true"});
        host.host = hostProps.h();
        host.fetchSuite = [](OfxPropertySetHandle, const char* n, int v) -> const void* { return self()->suite(n, v); };
        void* lib = openLibrary(file);
        if (!lib) { std::fprintf(stderr, "cannot load %s\n", file);
#ifndef _WIN32
            std::fprintf(stderr, "%s\n", dlerror());
#endif
            return; }
        auto count = reinterpret_cast<int (*)()>(findSymbol(lib, "OfxGetNumberOfPlugins"));
        auto get = reinterpret_cast<OfxPlugin* (*)(int)>(findSymbol(lib, "OfxGetPlugin"));
        if (!count || !get || count() < 1) return;
        plugin = get(0);
        plugin->setHost(&host);
    }
    OfxStatus call(const char* action, void* handle, Props* in, Props* out) {
        return plugin->mainEntry(action, handle, in ? in->h() : nullptr, out ? out->h() : nullptr);
    }
    bool describe() {
        call(kOfxActionLoad, nullptr, nullptr, nullptr);
        OfxStatus s = call(kOfxActionDescribe, desc.get(), nullptr, nullptr);
        if (s != kOfxStatOK && s != kOfxStatReplyDefault) return false;
        Props in; in.str(kOfxImageEffectPropContext, {kOfxImageEffectContextFilter});
        s = call(kOfxImageEffectActionDescribeInContext, context.get(), &in, nullptr);
        return s == kOfxStatOK || s == kOfxStatReplyDefault;
    }
    std::unique_ptr<Effect> create(int w, int h, const std::map<std::string, int>& savedInts = {},
                                   const std::map<std::string, std::string>& savedStrings = {}) {
        auto e = std::make_unique<Effect>();
        e->props.str(kOfxImageEffectPropContext, {kOfxImageEffectContextFilter});
        e->props.str(kOfxPropType, {kOfxTypeImageEffectInstance});
        e->props.dbl(kOfxImageEffectPropProjectSize, {double(w), double(h)}); e->props.dbl(kOfxImageEffectPropProjectOffset, {0, 0});
        e->props.dbl(kOfxImageEffectPropProjectExtent, {double(w), double(h)}); e->props.dbl(kOfxImageEffectPropProjectPixelAspectRatio, {1});
        e->props.dbl(kOfxImageEffectInstancePropEffectDuration, {100}); e->props.dbl(kOfxImageEffectPropFrameRate, {24});
        e->props.num(kOfxPropIsInteractive, {1}); e->props.ptr(kOfxPropInstanceData, nullptr);
        e->props.num(kOfxImageEffectInstancePropSequentialRender, {0});
        for (auto& n : context->order) {
            auto p = std::make_unique<Param>(*context->params[n]);
            auto& pr = p->props.m[kOfxParamPropDefault];
            if (!pr.d.empty()) { p->d[0] = pr.d[0]; if (pr.d.size() > 1) p->d[1] = pr.d[1]; }
            if (!pr.i.empty()) p->i = pr.i[0];
            if (!pr.s.empty()) p->sval = pr.s[0];
            if (auto it = savedInts.find(n); it != savedInts.end()) p->i = it->second;
            if (auto it = savedStrings.find(n); it != savedStrings.end()) p->sval = it->second;
            e->params[n] = std::move(p); e->order.push_back(n);
        }
        for (auto& c : context->clips) {
            auto k = std::make_unique<Clip>(*c.second);
            k->connected = c.first != "Depth";
            k->props.num(kOfxImageClipPropConnected, {k->connected}); k->props.str(kOfxImageEffectPropPixelDepth, {kOfxBitDepthFloat});
            k->props.str(kOfxImageEffectPropComponents, {kOfxImageComponentRGBA}); k->props.dbl(kOfxImagePropPixelAspectRatio, {1});
            k->props.str(kOfxImageClipPropUnmappedPixelDepth, {kOfxBitDepthFloat}); k->props.str(kOfxImageClipPropUnmappedComponents, {kOfxImageComponentRGBA});
            k->props.str(kOfxImageEffectPropPreMultiplication, {kOfxImageUnPreMultiplied});
            k->props.dbl(kOfxImageEffectPropFrameRange, {0, 100}); k->props.dbl(kOfxImageEffectPropFrameRate, {24});
            k->props.dbl("size", {double(w), double(h)});
            e->clips[c.first] = std::move(k);
        }
        OfxStatus s = call(kOfxActionCreateInstance, e.get(), nullptr, nullptr);
        if (s != kOfxStatOK && s != kOfxStatReplyDefault) return nullptr;
        return e;
    }
    void changed(Effect& e, const char* param) {
        Props in; in.str(kOfxPropType, {kOfxTypeParameter}); in.str(kOfxPropName, {param}); in.str(kOfxPropChangeReason, {kOfxChangeUserEdited});
        in.dbl(kOfxPropTime, {0}); in.dbl(kOfxImageEffectPropRenderScale, {1, 1});
        call(kOfxActionInstanceChanged, &e, &in, nullptr);
    }
    bool cuda = false;       // the graphics queue given to render is a CUDA stream
    double scale = 1;        // what the host says about the size it plays at
    OfxStatus render(Effect& e, double t, int w, int h, void* gpuQueue = nullptr, bool playing = false) {
        Props in; in.dbl(kOfxPropTime, {t}); in.str(kOfxImageEffectPropFieldToRender, {kOfxImageFieldNone});
        in.num(kOfxImageEffectPropRenderWindow, {0, 0, w, h}); in.dbl(kOfxImageEffectPropRenderScale, {scale, scale});
        in.num(kOfxImageEffectPropSequentialRenderStatus, {playing}); in.num(kOfxImageEffectPropInteractiveRenderStatus, {playing});
        in.num(kOfxImageEffectPropRenderQualityDraft, {0});
#ifdef __APPLE__
        const bool metal = true;
#else
        const bool metal = false;
#endif
        in.num(kOfxImageEffectPropOpenCLEnabled, {gpuQueue && !metal && !cuda}); in.ptr(kOfxImageEffectPropOpenCLCommandQueue, gpuQueue);
        in.num(kOfxImageEffectPropMetalEnabled, {gpuQueue && metal}); in.ptr(kOfxImageEffectPropMetalCommandQueue, gpuQueue);
        in.num(kOfxImageEffectPropCudaEnabled, {gpuQueue && cuda}); in.ptr(kOfxImageEffectPropCudaStream, gpuQueue);
        return call(kOfxImageEffectActionRender, &e, &in, nullptr);
    }
    bool identity(Effect& e, double t, int w, int h) {
        Props in, out; in.dbl(kOfxPropTime, {t}); in.str(kOfxImageEffectPropFieldToRender, {kOfxImageFieldNone});
        in.num(kOfxImageEffectPropRenderWindow, {0, 0, w, h}); in.dbl(kOfxImageEffectPropRenderScale, {1, 1});
        out.str(kOfxPropName, {""}); out.dbl(kOfxPropTime, {t});
        return call(kOfxImageEffectActionIsIdentity, &e, &in, &out) == kOfxStatOK && out.m[kOfxPropName].s[0] == "Source";
    }
    void destroy(std::unique_ptr<Effect> e) { call(kOfxActionDestroyInstance, e.get(), nullptr, nullptr); }

    // Viewer handles: calls the plugin's overlay with the pen at x, y.
    // What the plugin draws with the host's tools, in the order it was drawn.
    struct Drawn { OfxDrawPrimitive kind; std::vector<OfxPointD> points; OfxRGBAColourF color; std::string text; };
    std::vector<Drawn> drawn;
    OfxRGBAColourF color = {};
    bool draws = false;      // the host draws for the plugin, as OpenFX 1.5 describes
    double zoom = 1;         // picture units per screen pixel
    OfxStatus overlay(Effect& e, const char* action, double x = 0, double y = 0) {
        auto& p = desc->props.m[draws ? kOfxImageEffectPluginPropOverlayInteractV2 : kOfxImageEffectPluginPropOverlayInteractV1].p;
        if (p.empty() || !p[0]) return kOfxStatErrMissingHostFeature;
        if (!e.interact.m.count(kOfxPropEffectInstance)) {
            e.interact.ptr(kOfxPropEffectInstance, &e); e.interact.ptr(kOfxPropInstanceData, nullptr);
            e.interact.str(kOfxInteractPropSlaveToParam, {});
        }
        Props in; in.ptr(kOfxPropEffectInstance, &e); in.dbl(kOfxPropTime, {0}); in.dbl(kOfxImageEffectPropRenderScale, {1, 1});
        in.dbl(kOfxInteractPropPixelScale, {zoom, zoom});
        if (draws && !std::strcmp(action, kOfxInteractActionDraw)) in.ptr(kOfxInteractPropDrawContext, this);
        in.dbl(kOfxInteractPropBackgroundColour, {0, 0, 0});
        in.dbl(kOfxInteractPropPenPosition, {x, y}); in.dbl(kOfxInteractPropPenPressure, {1}); in.num(kOfxInteractPropPenViewportPosition, {int(x), int(y)});
        return reinterpret_cast<OfxPluginEntryPoint*>(p[0])(action, &e.interact, in.h(), nullptr);
    }

    static Props& P(OfxPropertySetHandle h) { return *reinterpret_cast<Props*>(h); }
    template <class T> static OfxStatus put(std::vector<T>& v, int i, T x) { if (i < 0) return kOfxStatErrBadIndex; if (int(v.size()) <= i) v.resize(size_t(i) + 1); v[size_t(i)] = x; return kOfxStatOK; }
    template <class T> static OfxStatus take(Props& p, const char* n, std::vector<T> Prop::*f, int i, T* x) {
        auto it = p.m.find(n);
        if (it == p.m.end()) return kOfxStatErrUnknown;
        auto& v = it->second.*f;
        if (i < 0 || i >= int(v.size())) return kOfxStatErrBadIndex;
        *x = v[size_t(i)];
        return kOfxStatOK;
    }

    // Names that Resolve 21 does not know. Using one fails there, so it fails here.
    static bool known(const std::string& n) {
        for (const char* x : {"OfxImageEffectPluginPropObsolete", "OfxImageEffectPropCPURenderSupported", "OfxImageEffectPropInAnalysis",
                              "OfxImageEffectPropMetalTextureEnabled", "OfxImageEffectPropMetalTextureSupported", "OfxImageEffectPropPluginHandle",
                              "OfxImageEffectPropThumbnailRender", "OfxImageEffectPropOCIOConfig", "OfxOpenGLPropPixelDepth",
                              "OfxParamHostPropSupportsStrChoice", "OfxParamPropChoiceOrder", "OfxParamPropColourManagement",
                              "kOfxImageClipPropDisplayTimeOffset"})
            if (n == x) return false;
        return true;
    }

    const void* suite(const std::string& n, int version) {
        static OfxPropertySuiteV1 ps = [] {
            OfxPropertySuiteV1 s{};
            s.propSetPointer = [](OfxPropertySetHandle h, const char* n, int i, void* v) { if (!known(n)) return OfxStatus(kOfxStatErrUnknown); return put(P(h).m[n].p, i, v); };
            s.propSetString = [](OfxPropertySetHandle h, const char* n, int i, const char* v) { if (!known(n)) return OfxStatus(kOfxStatErrUnknown); return put(P(h).m[n].s, i, std::string(v)); };
            s.propSetDouble = [](OfxPropertySetHandle h, const char* n, int i, double v) { if (!known(n)) return OfxStatus(kOfxStatErrUnknown); return put(P(h).m[n].d, i, v); };
            s.propSetInt = [](OfxPropertySetHandle h, const char* n, int i, int v) { if (!known(n)) return OfxStatus(kOfxStatErrUnknown); return put(P(h).m[n].i, i, v); };
            s.propSetPointerN = [](OfxPropertySetHandle h, const char* n, int c, void* const* v) { P(h).m[n].p.assign(v, v + c); return OfxStatus(kOfxStatOK); };
            s.propSetStringN = [](OfxPropertySetHandle h, const char* n, int c, const char* const* v) { P(h).m[n].s.assign(v, v + c); return OfxStatus(kOfxStatOK); };
            s.propSetDoubleN = [](OfxPropertySetHandle h, const char* n, int c, const double* v) { P(h).m[n].d.assign(v, v + c); return OfxStatus(kOfxStatOK); };
            s.propSetIntN = [](OfxPropertySetHandle h, const char* n, int c, const int* v) { P(h).m[n].i.assign(v, v + c); return OfxStatus(kOfxStatOK); };
            s.propGetPointer = [](OfxPropertySetHandle h, const char* n, int i, void** v) { return take(P(h), n, &Prop::p, i, v); };
            s.propGetString = [](OfxPropertySetHandle h, const char* n, int i, char** v) {
                auto it = P(h).m.find(n);
                if (it == P(h).m.end()) return OfxStatus(kOfxStatErrUnknown);
                if (i < 0 || i >= int(it->second.s.size())) return OfxStatus(kOfxStatErrBadIndex);
                *v = const_cast<char*>(it->second.s[size_t(i)].c_str()); return OfxStatus(kOfxStatOK); };
            s.propGetDouble = [](OfxPropertySetHandle h, const char* n, int i, double* v) { return take(P(h), n, &Prop::d, i, v); };
            s.propGetInt = [](OfxPropertySetHandle h, const char* n, int i, int* v) { return take(P(h), n, &Prop::i, i, v); };
            s.propGetPointerN = [](OfxPropertySetHandle h, const char* n, int c, void** v) { OfxStatus r = kOfxStatOK; for (int i = 0; i < c && !r; i++) r = take(P(h), n, &Prop::p, i, v + i); return r; };
            s.propGetStringN = [](OfxPropertySetHandle, const char*, int, char**) { return OfxStatus(kOfxStatErrUnsupported); };
            s.propGetDoubleN = [](OfxPropertySetHandle h, const char* n, int c, double* v) { OfxStatus r = kOfxStatOK; for (int i = 0; i < c && !r; i++) r = take(P(h), n, &Prop::d, i, v + i); return r; };
            s.propGetIntN = [](OfxPropertySetHandle h, const char* n, int c, int* v) { OfxStatus r = kOfxStatOK; for (int i = 0; i < c && !r; i++) r = take(P(h), n, &Prop::i, i, v + i); return r; };
            s.propReset = [](OfxPropertySetHandle h, const char* n) { P(h).m.erase(n); return OfxStatus(kOfxStatOK); };
            s.propGetDimension = [](OfxPropertySetHandle h, const char* n, int* c) {
                auto it = P(h).m.find(n); if (it == P(h).m.end()) { *c = 0; return OfxStatus(kOfxStatOK); }
                auto& q = it->second; *c = int(std::max(std::max(q.s.size(), q.d.size()), std::max(q.i.size(), q.p.size()))); return OfxStatus(kOfxStatOK); };
            return s;
        }();
        static OfxImageEffectSuiteV1 es = [] {
            OfxImageEffectSuiteV1 s{};
            s.getPropertySet = [](OfxImageEffectHandle e, OfxPropertySetHandle* h) { *h = reinterpret_cast<Effect*>(e)->props.h(); return OfxStatus(kOfxStatOK); };
            s.getParamSet = [](OfxImageEffectHandle e, OfxParamSetHandle* h) { *h = reinterpret_cast<OfxParamSetHandle>(e); return OfxStatus(kOfxStatOK); };
            s.clipDefine = [](OfxImageEffectHandle e, const char* n, OfxPropertySetHandle* h) {
                auto& c = reinterpret_cast<Effect*>(e)->clips[n]; c = std::make_unique<Clip>(); c->name = n; *h = c->props.h(); return OfxStatus(kOfxStatOK); };
            s.clipGetHandle = [](OfxImageEffectHandle e, const char* n, OfxImageClipHandle* h, OfxPropertySetHandle* p) {
                auto& m = reinterpret_cast<Effect*>(e)->clips; auto it = m.find(n); if (it == m.end()) return OfxStatus(kOfxStatErrBadHandle);
                *h = reinterpret_cast<OfxImageClipHandle>(it->second.get()); if (p) *p = it->second->props.h(); return OfxStatus(kOfxStatOK); };
            s.clipGetPropertySet = [](OfxImageClipHandle c, OfxPropertySetHandle* h) { *h = reinterpret_cast<Clip*>(c)->props.h(); return OfxStatus(kOfxStatOK); };
            s.clipGetImage = [](OfxImageClipHandle c, OfxTime t, const OfxRectD*, OfxPropertySetHandle* h) {
                std::lock_guard<std::mutex> g(self()->lock);
                Picture* p = self()->fetch(reinterpret_cast<Clip*>(c)->name, t);
                if (!p) return OfxStatus(kOfxStatFailed);
                self()->fetched++; *h = p->props.h(); return OfxStatus(kOfxStatOK); };
            s.clipReleaseImage = [](OfxPropertySetHandle) { std::lock_guard<std::mutex> g(self()->lock); self()->fetched--; return OfxStatus(kOfxStatOK); };
            s.clipGetRegionOfDefinition = [](OfxImageClipHandle c, OfxTime, OfxRectD* r) { auto& d = reinterpret_cast<Clip*>(c)->props.m["size"].d; *r = {0, 0, d[0], d[1]}; return OfxStatus(kOfxStatOK); };
            s.abort = [](OfxImageEffectHandle) { return 0; };
            s.imageMemoryAlloc = [](OfxImageEffectHandle, size_t, OfxImageMemoryHandle*) { return OfxStatus(kOfxStatErrMemory); };
            s.imageMemoryFree = [](OfxImageMemoryHandle) { return OfxStatus(kOfxStatOK); };
            s.imageMemoryLock = [](OfxImageMemoryHandle, void**) { return OfxStatus(kOfxStatErrMemory); };
            s.imageMemoryUnlock = [](OfxImageMemoryHandle) { return OfxStatus(kOfxStatOK); };
            return s;
        }();
        static OfxParameterSuiteV1 as = [] {
            OfxParameterSuiteV1 s{};
            s.paramDefine = [](OfxParamSetHandle h, const char* type, const char* n, OfxPropertySetHandle* p) {
                auto* e = reinterpret_cast<Effect*>(h);
                if (e->params.count(n)) { self()->problems.push_back(std::string("parameter defined twice: ") + n); return OfxStatus(kOfxStatErrExists); }
                auto x = std::make_unique<Param>(); x->type = type; x->name = n; *p = x->props.h();
                x->props.str(kOfxParamPropType, {type}); x->props.str(kOfxPropName, {n}); x->props.str(kOfxPropType, {kOfxTypeParameter});
                e->params[n] = std::move(x); e->order.push_back(n); return OfxStatus(kOfxStatOK); };
            s.paramGetHandle = [](OfxParamSetHandle h, const char* n, OfxParamHandle* o, OfxPropertySetHandle* p) {
                auto& m = reinterpret_cast<Effect*>(h)->params; auto it = m.find(n);
                if (it == m.end()) { self()->problems.push_back(std::string("unknown parameter: ") + n); return OfxStatus(kOfxStatErrUnknown); }
                *o = reinterpret_cast<OfxParamHandle>(it->second.get()); if (p) *p = it->second->props.h(); return OfxStatus(kOfxStatOK); };
            s.paramSetGetPropertySet = [](OfxParamSetHandle h, OfxPropertySetHandle* p) { *p = reinterpret_cast<Effect*>(h)->paramProps.h(); return OfxStatus(kOfxStatOK); };
            s.paramGetPropertySet = [](OfxParamHandle h, OfxPropertySetHandle* p) { *p = reinterpret_cast<Param*>(h)->props.h(); return OfxStatus(kOfxStatOK); };
            s.paramGetValue = getValue;
            s.paramGetValueAtTime = getValueAtTime;
            s.paramSetValue = setValue;
            s.paramSetValueAtTime = setValueAtTime;
            s.paramGetNumKeys = [](OfxParamHandle h, unsigned* n) { *n = unsigned(reinterpret_cast<Param*>(h)->keys.size()); return OfxStatus(kOfxStatOK); };
            s.paramGetKeyTime = [](OfxParamHandle h, unsigned n, OfxTime* t) {
                auto& k = reinterpret_cast<Param*>(h)->keys; if (n >= k.size()) return OfxStatus(kOfxStatErrBadIndex);
                *t = std::next(k.begin(), int(n))->first; return OfxStatus(kOfxStatOK); };
            s.paramDeleteKey = [](OfxParamHandle h, OfxTime t) { return OfxStatus(reinterpret_cast<Param*>(h)->keys.erase(t) ? kOfxStatOK : kOfxStatErrBadIndex); };
            s.paramEditBegin = [](OfxParamSetHandle, const char*) { return OfxStatus(kOfxStatOK); };
            s.paramEditEnd = [](OfxParamSetHandle) { return OfxStatus(kOfxStatOK); };
            return s;
        }();
        static OfxMemorySuiteV1 ms = {[](void*, size_t n, void** p) { *p = std::malloc(n); return OfxStatus(*p ? kOfxStatOK : kOfxStatErrMemory); },
                                      [](void* p) { std::free(p); return OfxStatus(kOfxStatOK); }};
        static OfxMultiThreadSuiteV1 ts = [] {
            OfxMultiThreadSuiteV1 s{};
            s.multiThread = [](OfxThreadFunctionV1 f, unsigned n, void* a) { for (unsigned i = 0; i < n; i++) f(i, n, a); return OfxStatus(kOfxStatOK); };
            s.multiThreadNumCPUs = [](unsigned* n) { *n = 1; return OfxStatus(kOfxStatOK); };
            s.multiThreadIndex = [](unsigned* n) { *n = 0; return OfxStatus(kOfxStatOK); };
            s.multiThreadIsSpawnedThread = [] { return 0; };
            s.mutexCreate = [](OfxMutexHandle* m, int) { *m = reinterpret_cast<OfxMutexHandle>(new std::recursive_mutex); return OfxStatus(kOfxStatOK); };
            s.mutexDestroy = [](const OfxMutexHandle m) { delete reinterpret_cast<std::recursive_mutex*>(m); return OfxStatus(kOfxStatOK); };
            s.mutexLock = [](const OfxMutexHandle m) { reinterpret_cast<std::recursive_mutex*>(m)->lock(); return OfxStatus(kOfxStatOK); };
            s.mutexUnLock = [](const OfxMutexHandle m) { reinterpret_cast<std::recursive_mutex*>(m)->unlock(); return OfxStatus(kOfxStatOK); };
            s.mutexTryLock = [](const OfxMutexHandle m) { return OfxStatus(reinterpret_cast<std::recursive_mutex*>(m)->try_lock() ? kOfxStatOK : kOfxStatFailed); };
            return s;
        }();
        static OfxMessageSuiteV2 gs = [] {
            OfxMessageSuiteV2 s{};
            s.message = s.setPersistentMessage = say;
            s.clearPersistentMessage = [](void*) { self()->lastMessage.clear(); return OfxStatus(kOfxStatOK); };
            return s;
        }();
        static OfxInteractSuiteV1 is = {[](OfxInteractHandle) { return OfxStatus(kOfxStatOK); }, [](OfxInteractHandle) { return OfxStatus(kOfxStatOK); },
                                        [](OfxInteractHandle h, OfxPropertySetHandle* p) { *p = reinterpret_cast<Props*>(h)->h(); return OfxStatus(kOfxStatOK); }};
        static OfxDrawSuiteV1 ds = [] {
            OfxDrawSuiteV1 s{};
            s.setColour = [](OfxDrawContextHandle c, const OfxRGBAColourF* x) { reinterpret_cast<MiniHost*>(c)->color = *x; return OfxStatus(kOfxStatOK); };
            s.setLineWidth = [](OfxDrawContextHandle, float) { return OfxStatus(kOfxStatOK); };
            s.draw = [](OfxDrawContextHandle c, OfxDrawPrimitive k, const OfxPointD* p, int n) {
                auto* h = reinterpret_cast<MiniHost*>(c);
                h->drawn.push_back({k, {p, p + n}, h->color, ""}); return OfxStatus(kOfxStatOK); };
            s.drawText = [](OfxDrawContextHandle c, const char* t, const OfxPointD* p, int) {
                auto* h = reinterpret_cast<MiniHost*>(c);
                h->drawn.push_back({kOfxDrawPrimitiveLines, {*p}, h->color, t}); return OfxStatus(kOfxStatOK); };
            return s;
        }();
        if (n == kOfxDrawSuite) return version == 1 && draws ? &ds : nullptr;
        if (n == kOfxInteractSuite) return &is;
        if (n == kOfxPropertySuite) return &ps;
        if (n == kOfxImageEffectSuite) return &es;
        if (n == kOfxParameterSuite) return &as;
        if (n == kOfxMemorySuite) return &ms;
        if (n == kOfxMultiThreadSuite) return &ts;
        // version 2, with messages that stay on screen, does not exist in Resolve
        if (n == kOfxMessageSuite) return version == 1 || newMessages ? &gs : nullptr;
        return nullptr;
    }
    // C variadics cannot be lambdas in GCC
    static OfxStatus getValue(OfxParamHandle h, ...) { va_list v; va_start(v, h); read(*reinterpret_cast<Param*>(h), v); va_end(v); return kOfxStatOK; }
    static OfxStatus getValueAtTime(OfxParamHandle h, OfxTime t, ...) {
        Param& p = *reinterpret_cast<Param*>(h);
        va_list v; va_start(v, t);
        if (p.keys.empty()) read(p, v);
        else {                              // two numbers on straight lines between the keys
            auto b = p.keys.lower_bound(t), a = b;
            if (b == p.keys.end()) a = b = std::prev(b); else if (b != p.keys.begin() && b->first != t) a = std::prev(b);
            const double k = a == b ? 0 : (t - a->first) / (b->first - a->first);
            *va_arg(v, double*) = a->second.first + k * (b->second.first - a->second.first);
            *va_arg(v, double*) = a->second.second + k * (b->second.second - a->second.second);
        }
        va_end(v); return kOfxStatOK;
    }
    static OfxStatus setValueAtTime(OfxParamHandle h, OfxTime t, ...) {
        Param& p = *reinterpret_cast<Param*>(h);
        if (p.type != kOfxParamTypeDouble2D) return kOfxStatErrUnsupported;
        va_list v; va_start(v, t); const double x = va_arg(v, double), y = va_arg(v, double); p.keys[t] = {x, y}; va_end(v); return kOfxStatOK;
    }
    static OfxStatus setValue(OfxParamHandle h, ...) {
        va_list v; va_start(v, h);
        Param& p = *reinterpret_cast<Param*>(h);
        if (p.type == kOfxParamTypeDouble) p.d[0] = va_arg(v, double);
        else if (p.type == kOfxParamTypeDouble2D) { p.d[0] = va_arg(v, double); p.d[1] = va_arg(v, double); }
        else if (p.type == kOfxParamTypeString) p.sval = va_arg(v, const char*);
        else p.i = va_arg(v, int);
        va_end(v);
        return kOfxStatOK;
    }
    static OfxStatus say(void*, const char*, const char*, const char* f, ...) {
        char b[4096]; va_list v; va_start(v, f); std::vsnprintf(b, sizeof b, f, v); va_end(v);
        self()->lastMessage = b;
        return kOfxStatOK;
    }
    static void read(Param& p, va_list v) {
        if (p.type == kOfxParamTypeDouble) *va_arg(v, double*) = p.d[0];
        else if (p.type == kOfxParamTypeDouble2D) { *va_arg(v, double*) = p.d[0]; *va_arg(v, double*) = p.d[1]; }
        else if (p.type == kOfxParamTypeString) *va_arg(v, char**) = const_cast<char*>(p.sval.c_str());
        else *va_arg(v, int*) = p.i;
    }
};

inline void setPicture(Picture& p, void* data, int w, int h, int rowBytes) {
    p.props.str(kOfxPropType, {kOfxTypeImage}); p.props.ptr(kOfxImagePropData, data);
    p.props.num(kOfxImagePropBounds, {0, 0, w, h}); p.props.num(kOfxImagePropRegionOfDefinition, {0, 0, w, h});
    p.props.num(kOfxImagePropRowBytes, {rowBytes}); p.props.str(kOfxImagePropField, {kOfxImageFieldNone});
    p.props.str(kOfxImagePropUniqueIdentifier, {"x"}); p.props.str(kOfxImageEffectPropPixelDepth, {kOfxBitDepthFloat});
    p.props.str(kOfxImageEffectPropComponents, {kOfxImageComponentRGBA}); p.props.str(kOfxImageEffectPropPreMultiplication, {kOfxImageUnPreMultiplied});
    p.props.dbl(kOfxImagePropPixelAspectRatio, {1}); p.props.dbl(kOfxImageEffectPropRenderScale, {1, 1});
}
