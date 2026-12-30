#include "filterart.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

struct Colour { float r, g, b, a; };
constexpr Colour kInk{0.91f, 0.90f, 0.87f, 1}, kGold{0.94f, 0.79f, 0.54f, 1}, kLens{0.12f, 0.31f, 0.34f, 1}, kDark{0.04f, 0.04f, 0.055f, 1};

struct Pen {
    Drawing d;
    void add(Shape::Kind k, std::vector<float> x, std::vector<float> y, Colour c, float width = 1, const std::string& text = "") {
        Shape s;
        s.kind = k; s.x = std::move(x); s.y = std::move(y); s.width = width; s.text = text;
        const float rgba[4] = {c.r, c.g, c.b, c.a};
        std::memcpy(s.rgba, rgba, sizeof rgba);
        d.shapes.push_back(std::move(s));
    }
    void line(std::vector<float> x, std::vector<float> y, Colour c, float width) { add(Shape::LINE, std::move(x), std::move(y), c, width); }
    // An outline with round corners. As round as it can be it is an ellipse.
    void box(float x0, float y0, float x1, float y1, float rx, float ry, Colour fill, Colour edge) {
        std::vector<float> x, y;
        for (int corner = 0; corner < 4; corner++) for (int i = 0; i <= 5; i++) {
            const float a = 1.5707963f * (float(corner) + float(i) / 5), c = std::cos(a), v = std::sin(a);
            x.push_back((corner == 0 || corner == 3 ? x1 - rx : x0 + rx) + rx * c);
            y.push_back((corner < 2 ? y1 - ry : y0 + ry) + ry * v);
        }
        add(Shape::FILL, x, y, fill);
        x.push_back(x[0]); y.push_back(y[0]);
        if (edge.a > 0) line(x, y, edge, 1.5f);
    }
    // Digits as lines, because not every host can draw text.
    void number(int n, float middle, float top) {
        static const char* const parts[] = {"abcdef", "bc", "abged", "abgcd", "fgbc", "afgcd", "afgedc", "abc", "abcdefg", "abcdfg"};
        const std::string t = std::to_string(n);
        const float w = 6, h = 11, step = 10;
        float x = middle - (float(t.size()) * step - (step - w)) / 2;
        for (char c : t) {
            for (const char* p = parts[c - '0']; *p; p++) {
                const float m = top + h / 2, b = top + h, r = x + w;
                switch (*p) {
                case 'a': line({x, r}, {top, top}, kGold, 1.8f); break;
                case 'b': line({r, r}, {top, m}, kGold, 1.8f); break;
                case 'c': line({r, r}, {m, b}, kGold, 1.8f); break;
                case 'd': line({x, r}, {b, b}, kGold, 1.8f); break;
                case 'e': line({x, x}, {m, b}, kGold, 1.8f); break;
                case 'f': line({x, x}, {top, m}, kGold, 1.8f); break;
                case 'g': line({x, r}, {m, m}, kGold, 1.8f); break;
                }
            }
            x += step;
        }
    }
};

constexpr float kPlateW = 26, kPlateH = 80, kSlant = 12, kTop = 18;

// A pane of glass that turns a little towards the viewer: u across, v down, 0 to 1.
void pane(Pen& pen, float x, const Filter& f) {
    auto X = [&](float u) { return x + kPlateW * u; };
    auto Y = [&](float u, float v) { return kTop + kSlant * u + kPlateH * v; };
    auto band = [&](float v0, float v1, Colour c) { pen.add(Shape::FILL, {X(0), X(1), X(1), X(0)}, {Y(0, v0), Y(1, v0), Y(1, v1), Y(0, v1)}, c); };
    auto stroke = [&](float u0, float v0, float u1, float v1) { pen.line({X(u0), X(u1)}, {Y(u0, v0), Y(u1, v1)}, kInk, 1.2f); };
    // glass is paler than the names of its colours, so show it stronger
    auto rich = [](Rgb c, float power) { const float m = std::max({c.r, c.g, c.b, 0.01f}); return Colour{std::pow(c.r / m, power), std::pow(c.g / m, power), std::pow(c.b / m, power), 0.85f}; };
    if (f.kind == "grad") {
        const Colour c = rich(f.grad, 0.75f);
        const bool grey = std::fabs(f.grad.r - f.grad.b) < 0.02f;
        band(0, 1, {0.6f, 0.65f, 0.68f, 0.18f});
        for (int i = 0; i < 8; i++) {
            const float a = 0.95f * std::min(1.0f, (8 - i) / 5.0f);
            band(i / 12.0f, (i + 1) / 12.0f, grey ? Colour{0.22f, 0.22f, 0.24f, a} : Colour{c.r, c.g, c.b, a});
        }
    } else if (f.kind == "color") band(0, 1, rich(f.tint, 1.6f));
    else band(0, 1, f.kind == "diffusion" ? Colour{0.75f, 0.73f, 0.69f, 0.4f} : Colour{0.65f, 0.7f, 0.74f, 0.25f});
    if (f.kind == "net")
        for (int i = 1; i < 8; i++) {
            if (i < 4) stroke(i / 4.0f, 0, i / 4.0f, 1);
            stroke(0, i / 8.0f, 1, i / 8.0f);
        }
    if (f.kind == "star" || f.kind == "streak")
        for (int i = 0; i < f.lines; i++) {
            const float a = 3.14159265f * (float(i) / f.lines + (f.lines == 1 ? 0 : 0.25f)), u = 0.42f * std::cos(a), v = 0.2f * std::sin(a);
            stroke(0.5f - u, 0.5f - v, 0.5f + u, 0.5f + v);
        }
    pen.line({X(0), X(1), X(1), X(0), X(0)}, {Y(0, 0), Y(1, 0), Y(1, 1), Y(0, 1), Y(0, 0)}, kInk, 1.6f);
}

}  // namespace

Drawing drawFilters(const std::vector<Placed>& filters, float wide, float letter, float line) {
    Pen pen;
    const size_t n = filters.size();
    if (!n) return pen.d;
    float longest = 0;
    for (auto& f : filters) longest = std::max(longest, letter * float(f.filter->name.size()));
    // light, the filters, the lens
    const float first = std::max(54.0f, longest / 2 - kPlateW / 2 + 8), last = 106;
    const float room = (wide - first - last - kPlateW) / std::max(1.0f, float(n) - 1);
    int rows = 1;                                               // names take turns when they are close together
    while (rows <= 3 && std::min(room, 120.0f) * float(rows) < longest + 6) rows++;
    const bool names = line > 0 && rows <= 3 && first + kPlateW + last <= wide;
    const float left = names ? first : 54;
    const float most = names ? std::max((longest + 6) / float(rows), 46.0f) : 60;
    const float step = std::max(std::min(names ? room : (wide - left - last - kPlateW) / std::max(1.0f, float(n) - 1), most), 1.0f);
    const float lens = left + step * float(n - 1) + kPlateW + 24;
    const float number = kTop + kPlateH + kSlant + 8, text = number + 11 + 4;
    pen.d.w = lens + last - 24;
    pen.d.h = names ? text + line * float(std::min(rows, int(n))) + 8 : number + 11 + 10;
    pen.box(0, 0, pen.d.w, pen.d.h, 8, 8, {kDark.r, kDark.g, kDark.b, 0.88f}, {0, 0, 0, 0});
    const float mid = kTop + (kPlateH + kSlant) / 2;
    // the hood, open towards the light
    pen.add(Shape::FILL, {10, 44, 44, 10}, {kTop - 6, kTop + 10, 2 * mid - kTop - 10, 2 * mid - kTop + 6}, {0.16f, 0.16f, 0.18f, 0.9f});
    pen.line({10, 44, 44, 10, 10}, {kTop - 6, kTop + 10, 2 * mid - kTop - 10, 2 * mid - kTop + 6, kTop - 6}, {0.43f, 0.43f, 0.44f, 1}, 1.2f);
    pen.line({16, 38}, {mid, mid}, kGold, 2);
    pen.line({31, 38, 31}, {mid - 6, mid, mid + 6}, kGold, 2);
    for (size_t i = 0; i < n; i++) {
        const float x = left + step * float(i), centre = x + kPlateW / 2;
        pane(pen, x, *filters[i].filter);
        pen.number(filters[i].number, centre, number);
        if (names) pen.add(Shape::TEXT, {centre}, {text + line * (float(int(i) % rows) + 0.8f)}, kInk, 1, filters[i].filter->name);
    }
    pen.box(lens + 10, mid - 28, lens + 72, mid + 28, 4, 4, kLens, kInk);
    pen.box(lens, mid - 36, lens + 15, mid + 36, 3, 3, kLens, kInk);
    pen.box(lens + 2.5f, mid - 30, lens + 12.5f, mid + 30, 5, 30, kDark, kGold);
    if (line > 0) pen.add(Shape::TEXT, {lens + 36}, {number + 11}, kInk, 1, "Lens");
    return pen.d;
}

std::string filterOrder(const std::vector<Placed>& filters) {
    if (filters.empty()) return "No filters";
    std::string s = "Front";
    for (auto& f : filters) s += " > " + f.filter->name;
    return s + " > Lens";
}
