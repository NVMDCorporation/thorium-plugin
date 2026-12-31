#include "color.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <lcms2.h>

namespace photo {
namespace {

float decode(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }       // as in the kernels
float encode(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f; }

float fromHalf(uint16_t h) {
    const int e = h >> 10 & 31;
    const float m = float(h & 1023), v = e == 0 ? m * 5.9604645e-8f : e == 31 ? 65504.0f : std::ldexp(1024 + m, e - 25);
    return h & 32768 ? -v : v;
}
uint16_t toHalf(float f) {
    const uint16_t s = f < 0 ? 32768 : 0;
    const float a = std::min(std::fabs(f), 65504.0f);
    if (!(a > 0)) return s;
    if (a < 6.103515625e-5f) return uint16_t(s | int(a * 16777216.0f + 0.5f));
    int e;
    const float m = std::frexp(a, &e);                       // 0.5 to 1
    return uint16_t(s | std::min(((e + 14) << 10) + int((m * 2 - 1) * 1024 + 0.5f), 31743));
}
float take(const uint8_t* p, Sample s) {
    if (s == Sample::U8) return float(*p) / 255;
    if (s == Sample::F32) { float v; std::memcpy(&v, p, 4); return std::isfinite(v) ? v : 0; }
    uint16_t v;
    std::memcpy(&v, p, 2);
    return s == Sample::U16 ? float(v) / 65535 : fromHalf(v);
}
void give(uint8_t* p, Sample s, float v, float grain) {
    if (s == Sample::U8) *p = uint8_t(std::min(std::max(v * 255 + 0.5f + grain, 0.0f), 255.0f));
    else if (s == Sample::F32) std::memcpy(p, &v, 4);
    else {
        const uint16_t u = s == Sample::U16 ? uint16_t(std::min(std::max(v * 65535 + 0.5f, 0.0f), 65535.0f)) : toHalf(v);
        std::memcpy(p, &u, 2);
    }
}
// Even noise of one step, so that soft gradients keep no edges in 8 bits. The same every time.
float grainAt(int x, int y, int c) {
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(c) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float((h ^ (h >> 16)) & 0xFFFF) / 65536 - 0.5f;
}

cmsHPROFILE linearRec709() {
    const cmsCIExyY white = {0.3127, 0.3290, 1};
    const cmsCIExyYTRIPLE colors = {{0.64, 0.33, 1}, {0.30, 0.60, 1}, {0.15, 0.06, 1}};
    cmsToneCurve* line = cmsBuildGamma(nullptr, 1);
    cmsToneCurve* all[3] = {line, line, line};
    cmsHPROFILE p = cmsCreateRGBProfile(&white, &colors, all);
    cmsFreeToneCurve(line);
    return p;
}

// Between a profile and linear light. Without one the file is taken for sRGB, for
// which nothing but the curve is needed, and that is already the work picture's.
struct Change {
    cmsHTRANSFORM t = nullptr;
    Change(const Bytes& icc, bool in, bool colors) {
        if (icc.empty() || !colors) return;
        cmsHPROFILE own = cmsOpenProfileFromMem(icc.data(), cmsUInt32Number(icc.size()));
        if (!own) return;                                   // broken: better sRGB than nothing
        if (cmsGetColorSpace(own) != cmsSigRgbData) {
            cmsCloseProfile(own);
            throw Problem("This photo's color profile isn't for RGB. Export it as an RGB TIFF.");
        }
        cmsHPROFILE work = linearRec709();
        const cmsUInt32Number flags = cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE;
        t = in ? cmsCreateTransform(own, TYPE_RGB_FLT, work, TYPE_RGB_FLT, INTENT_RELATIVE_COLORIMETRIC, flags)
               : cmsCreateTransform(work, TYPE_RGB_FLT, own, TYPE_RGB_FLT, INTENT_RELATIVE_COLORIMETRIC, flags);
        cmsCloseProfile(own);
        cmsCloseProfile(work);
        if (!t) throw Problem("This photo's color profile can't be used. Export it with Adobe RGB, sRGB or ProPhoto RGB.");
    }
    ~Change() { if (t) cmsDeleteTransform(t); }
    Change(const Change&) = delete;
    Change& operator=(const Change&) = delete;
};

void readRow(const Picture& p, const Change& c, int y, std::vector<float>& line, float* out) {
    const size_t unit = size_t(bytesOf(p.sample)), step = unit * size_t(p.channels);
    const uint8_t* from = p.row(y);
    line.resize(size_t(p.w) * 3);
    for (int x = 0; x < p.w; x++) for (int k = 0; k < 3; k++) line[size_t(3 * x + k)] = take(from + size_t(x) * step + (p.colors == 3 ? size_t(k) * unit : 0), p.sample);
    if (c.t) {
        cmsDoTransform(c.t, line.data(), line.data(), cmsUInt32Number(p.w));
        for (float& v : line) v = encode(v);
    }
    for (int x = 0; x < p.w; x++) { for (int k = 0; k < 3; k++) out[4 * x + k] = line[size_t(3 * x + k)]; out[4 * x + 3] = 1; }
}

}  // namespace

Work toWork(const Picture& p) {
    Work o;
    o.w = p.w; o.h = p.h;
    o.rgba.resize(size_t(p.w) * size_t(p.h) * 4);
    const Change c(p.icc, true, p.colors == 3);
    inParts(p.h, [&](int a, int b) {
        std::vector<float> line;
        for (int y = a; y < b; y++) readRow(p, c, y, line, o.row(y));
    });
    return o;
}

Work toWork(const Picture& p, int x0, int y0, int w, int h) {
    Work o;
    o.w = w; o.h = h;
    o.rgba.resize(size_t(w) * size_t(h) * 4);
    const Change c(p.icc, true, p.colors == 3);
    inParts(h, [&](int a, int b) {
        std::vector<float> line, all(size_t(p.w) * 4);
        for (int y = a; y < b; y++) { readRow(p, c, y0 + y, line, all.data()); std::memcpy(o.row(y), &all[size_t(4 * x0)], size_t(w) * 16); }
    });
    return o;
}

namespace {
// Averages rows from row(y, out) down to w * h.
template <class Row> Work shrink(int fw, int fh, int w, int h, Row row) {
    Work o;
    o.w = w; o.h = h;
    o.rgba.assign(size_t(w) * size_t(h) * 4, 0);
    const double sx = double(fw) / w, sy = double(fh) / h;
    inParts(h, [&](int a, int b) {
        std::vector<float> in(size_t(fw) * 4), thin(size_t(w) * 4);
        int have = -1;
        for (int y = a; y < b; y++) {
            const double y0 = y * sy, y1 = (y + 1) * sy;
            float* to = o.row(y);
            for (int j = int(y0); j < fh && j < y1; j++) {
                if (have != j) {
                    row(j, in.data());
                    have = j;
                    for (int x = 0; x < w; x++) {
                        const double x0 = x * sx, x1 = (x + 1) * sx;
                        double s[3] = {0, 0, 0};
                        for (int i = int(x0); i < fw && i < x1; i++) {
                            const double k = std::min(x1, i + 1.0) - std::max(x0, double(i));
                            for (int c = 0; c < 3; c++) s[c] += k * double(in[size_t(4 * i + c)]);
                        }
                        for (int c = 0; c < 3; c++) thin[size_t(4 * x + c)] = float(s[c] / sx);
                    }
                }
                const float k = float((std::min(y1, j + 1.0) - std::max(y0, double(j))) / sy);
                for (int i = 0; i < 4 * w; i++) to[i] += k * thin[size_t(i)];
            }
            for (int x = 0; x < w; x++) to[4 * x + 3] = 1;
        }
    });
    return o;
}
}  // namespace

Work toSmall(const Picture& p, int longest) {
    const double k = std::min(1.0, double(longest) / std::max(p.w, p.h));
    const Change c(p.icc, true, p.colors == 3);
    return shrink(p.w, p.h, std::max(1, int(p.w * k + 0.5)), std::max(1, int(p.h * k + 0.5)), [&](int y, float* out) {
        thread_local std::vector<float> line;
        readRow(p, c, y, line, out);
    });
}
Work resized(const Work& from, int w, int h) {
    return shrink(from.w, from.h, w, h, [&](int y, float* out) { std::memcpy(out, from.row(y), size_t(from.w) * 16); });
}

void fromWork(const Work& from, Picture& p) {
    const Change c(p.icc, false, p.colors == 3);
    const size_t unit = size_t(bytesOf(p.sample)), step = unit * size_t(p.channels);
    inParts(p.h, [&](int a, int b) {
        std::vector<float> line(size_t(p.w) * 3);
        for (int y = a; y < b; y++) {
            const float* in = from.row(y);
            uint8_t* to = p.row(y);
            for (int x = 0; x < p.w; x++) for (int k = 0; k < 3; k++) line[size_t(3 * x + k)] = c.t ? decode(in[4 * x + k]) : in[4 * x + k];
            if (c.t) cmsDoTransform(c.t, line.data(), line.data(), cmsUInt32Number(p.w));
            for (int x = 0; x < p.w; x++) {
                float* v = &line[size_t(3 * x)];
                if (p.colors == 1) give(to + size_t(x) * step, p.sample, encode(0.2126f * decode(v[0]) + 0.7152f * decode(v[1]) + 0.0722f * decode(v[2])), grainAt(x, y, 0));
                else for (int k = 0; k < 3; k++) give(to + size_t(x) * step + size_t(k) * unit, p.sample, v[k], grainAt(x, y, k));
            }
        }
    });
}

Screen::Screen(const Bytes& icc) {
    cmsHPROFILE own = icc.empty() ? nullptr : cmsOpenProfileFromMem(icc.data(), cmsUInt32Number(icc.size()));
    if (own && cmsGetColorSpace(own) != cmsSigRgbData) { cmsCloseProfile(own); own = nullptr; }
    if (!own) return;
    cmsHPROFILE work = linearRec709();
    change_ = cmsCreateTransform(work, TYPE_RGB_FLT, own, TYPE_RGB_FLT, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE | cmsFLAGS_BLACKPOINTCOMPENSATION);
    cmsCloseProfile(own);
    cmsCloseProfile(work);
}
Screen::~Screen() { if (change_) cmsDeleteTransform(change_); }

void Screen::show(const Work& from, int x0, int y0, int w, int h, uint8_t* to) const {
    inParts(h, [&](int a, int b) {
        std::vector<float> line(size_t(w) * 3);
        for (int y = a; y < b; y++) {
            const float* in = from.row(y0 + y) + 4 * x0;
            uint8_t* out = to + size_t(y) * size_t(w) * 4;
            for (int x = 0; x < w; x++) for (int k = 0; k < 3; k++) line[size_t(3 * x + k)] = change_ ? decode(in[4 * x + k]) : in[4 * x + k];
            if (change_) cmsDoTransform(change_, line.data(), line.data(), cmsUInt32Number(w));
            for (int x = 0; x < w; x++) { for (int k = 0; k < 3; k++) give(out + 4 * x + k, Sample::U8, line[size_t(3 * x + k)], 0); out[4 * x + 3] = 255; }
        }
    });
}

Bytes Screen::displayP3() {
    const cmsCIExyY white = {0.3127, 0.3290, 1};
    const cmsCIExyYTRIPLE colors = {{0.680, 0.320, 1}, {0.265, 0.690, 1}, {0.150, 0.060, 1}};
    const cmsFloat64Number srgb[] = {2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045};
    cmsToneCurve* curve = cmsBuildParametricToneCurve(nullptr, 4, srgb);
    cmsToneCurve* all[3] = {curve, curve, curve};
    cmsHPROFILE p = cmsCreateRGBProfile(&white, &colors, all);
    cmsFreeToneCurve(curve);
    cmsUInt32Number n = 0;
    cmsSaveProfileToMem(p, nullptr, &n);
    Bytes b(n);
    cmsSaveProfileToMem(p, b.data(), &n);
    cmsCloseProfile(p);
    return b;
}

}  // namespace photo
