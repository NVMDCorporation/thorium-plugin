#include "engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

const char* const kKernelNames[K_COUNT] = {"k_prep", "k_down", "k_bokeh", "k_aberr", "k_up",
                                           "k_bright", "k_streak", "k_tint", "k_ghost", "k_final", "k_shrink", "k_load", "k_store",
                                           "k_merge", "k_scale", "k_crowd", "k_coc", "k_peak", "k_place", "k_seek"};

static_assert(MAX_MIPS > 8 || sizeof(Params) + sizeof(Pass) <= 4000, "CUDA allows 4 KB of kernel arguments");

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kGolden = 2.399963230f;     // the angle that never lines up with itself
constexpr size_t kPixel = 4 * sizeof(float);

float clampv(float x, float a, float b) { return std::min(std::max(x, a), b); }
int half(int x) { return std::max(1, (x + 1) / 2); }

// Radius of the aperture opening at an angle, 0..1.
float bladeEdge(const Lens& l, float a) {
    if (l.shape == 2) return 1.0f - 0.42f * std::exp(-3.2f * (1.0f - std::cos(a)));   // notched on one side
    if (l.blades < 3) return 1.0f;
    // wide open the blades are out of the way, and the barrel is round
    const float shut = l.marks.empty() ? 1.0f : clampv(-4 * std::log2(l.opening), 0, 1);
    if (shut <= 0) return 1.0f;
    float seg = 2.0f * kPi / l.blades;
    a = std::fmod(a + 100.0f * kPi + 0.35f, seg) - 0.5f * seg;
    float poly = l.shape == 1
        ? 0.62f + 0.38f * std::pow(std::fabs(a) / (0.5f * seg), 1.3f)                  // points between the blades
        : std::cos(0.5f * seg) / std::cos(a);
    float r = clampv(l.round, 0, 1);
    if (l.shape == 1) r *= 0.5f;
    return 1.0f - (1.0f - poly) * (1.0f - r) * shut;
}

float apertureEdge(const Lens& l, float a) {
    // a plate that cuts the top and the bottom off
    const float up = std::fabs(std::sin(a));
    return std::min(bladeEdge(l, a), l.flat > 0 ? std::max(1.0f - l.flat, 0.1f) / std::max(up, 0.01f) : 1.0f);
}

// Largest scale that keeps every output pixel inside the source picture.
float fillScale(float cx, float cy, float invR, int w, int h, float k1, float k2, float ax) {
    auto fits = [&](float s) {
        for (int e = 0; e < 4; e++)
            for (int i = 0; i <= 32; i++) {
                float t = i / 32.0f;
                float x = e == 0 ? 0 : e == 1 ? float(w) : t * w;
                float y = e == 2 ? 0 : e == 3 ? float(h) : t * h;
                float dx = (x - cx) * invR * s, dy = (y - cy) * invR * s;
                float q = dx * dx + dy * dy, m = 1 + k1 * q + k2 * q * q;
                float sx = cx + dx * (m + ax * dy * dy) / invR, sy = cy + dy * m / invR;
                if (sx < -0.01f || sy < -0.01f || sx > w + 0.01f || sy > h + 0.01f) return false;
            }
        return true;
    };
    float lo = 0.3f, hi = 1.6f;
    if (!fits(lo)) return 1.0f;
    for (int i = 0; i < 24; i++) {
        float m = 0.5f * (lo + hi);
        (fits(m) ? lo : hi) = m;
    }
    return lo;
}

Rgb tinted(Rgb c, float amount) {
    float l = 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
    l = std::max(l, 1e-4f);
    auto f = [&](float v) { return std::pow(std::max(v / l, 1e-3f), amount); };
    Rgb o{f(c.r), f(c.g), f(c.b)};
    float n = 0.2126f * o.r + 0.7152f * o.g + 0.0722f * o.b;
    return {o.r / n, o.g / n, o.b / n};
}

}  // namespace

// Levels in @flare lines are what the photos show. These make a clipped lamp do the same.
constexpr float kLine = 6.0f, kSpot = 1.0f;

// The same brightness in another hue.
static Rgb turned(Rgb c, float degrees) {
    if (degrees == 0) return c;
    const float a = degrees * kPi / 180, k = std::cos(a), z = std::sin(a);
    const float y = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
    const float i = 0.596f * c.r - 0.274f * c.g - 0.322f * c.b, q = 0.211f * c.r - 0.523f * c.g + 0.312f * c.b;
    const float u = i * k - q * z, v = i * z + q * k;
    return {std::max(y + 0.956f * u + 0.621f * v, 0.0f), std::max(y - 0.272f * u - 0.647f * v, 0.0f), std::max(y - 1.106f * u + 1.703f * v, 0.0f)};
}

// What becomes of a coating's colour when light hits it at an angle, as from a lamp
// in the corner of the picture. A quarter-wave layer looks thinner from the side, so
// its darkest colour moves towards blue: a blue streak turns violet, an amber one paler.
Rgb leaning(Rgb c) {
    const float blue = clampv(std::log2((c.b + 0.02f) / (c.r + 0.02f)), -3, 3);
    const float layer = 0.52f + 0.035f * blue;                         // the wavelength it stops best
    auto back = [&](float um, float upright) {
        const float r1 = -0.1597f, r2 = -0.0738f;                      // air to layer, layer to glass
        const float x = 2 * r1 * r2 * std::cos(kPi * layer / um * upright);
        return (r1 * r1 + r2 * r2 + x) / (1 + r1 * r1 * r2 * r2 + x);
    };
    const float side = 0.9f;                                           // about 35 degrees
    return {c.r * back(0.61f, side) / back(0.61f, 1), c.g * back(0.54f, side) / back(0.54f, 1), c.b * back(0.465f, side) / back(0.465f, 1)};
}

bool isUntouched(const Settings& s) {
    bool filtered = s.diopter;
    for (auto& f : s.filters) filtered |= f.filter && f.strength > 0;
    return s.strength <= 0 && s.view == VIEW_RESULT && !filtered && s.rmDist == 0 && s.rmVig == 0 && s.rmCa == 0;
}

Traits traitsOf(const Lens& lens, float closed, bool blurs) {
    const Lens l = closeIris(lens, closed);
    std::vector<Ray> rays;
    Settings s;
    s.closed = closed;
    Params p;
    buildParams(lens, s, 1920, 1080, true, p, &rays);
    Traits t{};
    t.swirl = blurs && (l.swirl != 0 || l.turn != 0 || l.lean != 0 || l.grow != 0 || l.cat != 0 || l.cut != 0);
    t.bokeh = blurs;
    t.oval = blurs && l.squeeze != 1;
    t.glow = l.glow > 0;
    t.veil = l.veil > 0;
    t.streak = !rays.empty();
    t.ghost = p.ghostCount > 0 || p.haloGain > 0;
    t.soft = l.soft != 0 || l.coma != 0 || l.field != 0;
    t.ca = l.ca != 0 || (blurs && (l.loca != 0 || l.optics));
    t.dist = p.k1 != 0 || p.k2 != 0 || p.ax != 0;
    t.vig = l.vig != 0;
    t.colour = std::fabs(p.cR - 1) + std::fabs(p.cB - 1) + std::fabs(p.eR - 1) + std::fabs(p.eB - 1) > 1e-3f || l.contrast != 0;
    t.breathe = l.breathe != 0;
    return t;
}

void buildParams(const Lens& lens, const Settings& u, int w, int h, bool hasDepth, Params& p, std::vector<Ray>* rays) {
    std::memset(&p, 0, sizeof p);
    const Lens l = closeIris(lens, u.closed);
    const float s = clampv(u.strength, 0, 2);
    // Most lenses are gentle in these. Past 100 the sliders climb faster, so that 200 shows on any footage.
    auto steep = [](float m, float power) { return m > 1 ? std::pow(m, power) : m; };
    // From 200 to 300 is beyond any real lens: each slider runs on to a look as strong as
    // "goal" on every lens that has the trait, and to at least "least" times what 200 gives.
    // "now" is how strong the trait is at 100, in the same unit as the goal.
    auto beyond = [](float m) { const float t = clampv(m - 2, 0, 1); return 0.5f * t * (1 + t); };
    auto push = [&](float m, float power, float now, float goal, float least) {
        if (m <= 2) return steep(m, power);
        const float at200 = steep(2, power), more = clampv(goal / std::max(std::fabs(now) * at200, 1e-6f), least, 25);
        return at200 * (1 + (more - 1) * beyond(m));
    };
    auto most = [](std::initializer_list<float> v) { float m = 0; for (float x : v) m = std::max(m, std::fabs(x)); return m; };
    auto cast = [&](const Rgb& c) { return most({std::log2(c.r / c.b), std::log2(c.r / c.g), std::log2(c.b / c.g)}); };
    float texture = most({0.5f * l.rim, 0.5f * l.arc, 0.6f * l.onion});
    for (int i = 0; i < 8 && l.disc[0] > 0; i++) texture = std::max(texture, std::fabs(l.disc[i] - 1));
    const bool curved = l.turn != 0 || l.lean != 0;
    // discs that shrink towards the corners keep some size
    const float by = u.mSwirl > 2 ? 2 + 4 * beyond(u.mSwirl) : u.mSwirl;
    const float shrink = u.mSwirl > 2 ? std::max(l.grow * by, std::min(-0.35f, 2 * l.grow)) : l.grow * by;
    const float mSwirl = push(u.mSwirl, 1, curved ? most({(l.turn - l.field) / 90, (l.lean - l.field) / 90, l.swirl / 2, l.grow / 2}) : most({l.swirl / 2, l.grow / 2}), 1, 1.6f),
                mBokeh = push(u.mBokeh, 2, texture, 2.2f, 2),
                mSqueeze = push(u.mSqueeze, 1, l.squeeze - 1, 3, 1.6f),
                mGlow = push(u.mGlow, 2, l.glow, 0.96f, 1.3f), mVeil = push(u.mVeil, 2, l.veil, 0.8f, 2),
                mSoft = push(u.mSoft, 1, most({l.soft, l.coma, l.field}), 55, 3),
                mCa = push(u.mCa, 2, l.ca, 22, 2.5f),
                mVig = push(u.mVig, 1, l.vig, 4.5f, 1.8f),
                mTint = std::min(push(u.mColour, 1, most({cast(glassColour(l, false)), cast(glassColour(l, true))}), 1.3f, 2), 14.0f),
                mContrast = push(u.mColour, 1, l.contrast, 0.22f, 2),
                mBreathe = push(u.mBreathe, 1, l.breathe, 0.35f, 2),
                mStreak = u.mStreak * (1 + 3 * beyond(u.mStreak)), mGhost = steep(std::min(u.mGhost, 2.0f), 3.5f) * (1 + 4 * beyond(u.mGhost));
    const int longest = std::max(w, h);                  // a camera on its side sees the same through its lens
    const float ps = longest / 1920.0f;

    p.w = w; p.h = h;
    p.transfer = u.transfer;
    p.taps = u.draft ? 40 : MAX_TAPS;
    p.bicubic = u.draft ? 0 : 1;
    p.mergeFrom = u.draft ? 1.0f : longest >= 2560 ? 3.0f : 4.0f;
    p.turns = u.draft ? 1 : u.best ? 6 : 2;
    p.view = u.view;
    p.renderScale = ps;
    p.splitPos = u.splitPos;
    p.cx = w * (0.5f + u.centreX);
    p.cy = h * (0.5f + u.centreY);
    p.invR = 2.0f / std::sqrt(float(w) * w + float(h) * h);

    const bool display = u.transfer >= 1 && u.transfer <= 3;
    p.hiT = display ? 0.6f : 1.0f;
    p.hiK = (display ? 40.0f : 0.4f) * clampv(u.highlights, 0, 1) * (1 + 5 * beyond(1 + clampv(2 * u.highlights - 1, 0, 2)));

    p.rmK = -0.25f * u.rmDist;
    p.rmVig = 1.5f * u.rmVig;
    p.rmCA = 0.004f * u.rmCa;
    p.rmScale = p.rmK != 0 ? fillScale(0.5f * w, 0.5f * h, p.invR, w, h, p.rmK, 0, 0) : 1.0f;

    // depth and blur
    p.hasDepth = hasDepth;
    p.focus = u.focus;
    p.focusRange = u.focusRange;
    p.focusPick = u.focusPick;
    p.focusX = u.focusX; p.focusY = u.focusY;
    p.depthInvert = u.depthInvert;
    p.depthNear = std::max(u.depthNear, u.depthFar + 0.01f);
    p.depthFar = u.depthFar;
    p.depthGamma = std::exp2(-2 * clampv(u.depthBalance, -1, 1));        // positive brings the middle nearer
    p.edgeClean = u.edgeClean;
    const float blur = std::max(u.blur, 0.0f) * l.size * s;
    p.maxCoc = hasDepth ? std::min(70.0f * blur, 160.0f) * ps : 0;
    // with no depth map the curved focus field still melts the frame edges
    p.fieldCurve = clampv(l.field * s * mSoft + (hasDepth ? 0.0f : 25.0f * blur), -120, 120) * ps;

    float sq = 1 + (l.squeeze - 1) * std::min(std::min(s, 1.5f) * mSqueeze, std::max(mSqueeze, 2.0f));
    sq = clampv(sq, 1, 3 + 1.5f * beyond(u.mSqueeze));
    p.sqx = 1 / std::sqrt(sq);
    p.sqy = std::sqrt(sq);
    p.swirl = l.swirl * s * mSwirl;
    // The blur radius already has the average of the two curved fields in it.
    p.turn = curved ? (l.turn - l.field) * s * mSwirl * ps : 0;
    p.lean = curved ? (l.lean - l.field) * s * mSwirl * ps : 0;
    p.grow = u.mSwirl > 2 && l.grow < 0 ? shrink * s : l.grow * s * mSwirl;
    // cat's eyes alone end as slivers, so past them the discs turn into a swirl of their own
    if (l.swirl != 0 || curved || l.grow != 0 || l.cat != 0 || l.cut != 0) p.swirl += 2.0f * std::min(s, 1.0f) * beyond(u.mSwirl);
    // The front of the barrel clips what the scene sees of the iris, which a squeeze
    // makes narrow. The back clips the round iris itself, in the squeezed picture.
    const float clip = s * (u.mSwirl > 2 ? 2 + 2 * beyond(u.mSwirl) : u.mSwirl);
    p.catX = p.catY = l.cat * clip;
    p.catR = l.catr;
    p.cutX = l.cut * clip * p.sqx;
    p.cutY = l.cut * clip * p.sqy;
    p.cutR = l.cutr;
    // Some light must pass both ends of the barrel: a lamp far out that lost all of it would
    // stay sharp. From this far out the cat's eyes get no thinner.
    p.clipFrom = 1e6f;
    if (clip > 1) {
        const float narrow = p.sqx / p.sqy, keep = 0.01f + 0.11f * beyond(u.mSwirl);
        const int n = 300;
        auto left = [&](float r, float way) {
            const float x = r * std::cos(way), y = r * std::sin(way), wide = 1 + p.grow * r * r;
            int in = 0;
            for (int i = 0; i < n; i++) {
                const float q = wide * std::sqrt((i + 0.5f) / n), a = i * kGolden, vx = q * std::cos(a), vy = q * std::sin(a);
                in += (l.cat <= 0 || std::hypot(vx * narrow + x * p.catX, vy + y * p.catY) < l.catr) &&
                      (l.cut <= 0 || std::hypot(vx - x * p.cutX, vy - y * p.cutY) < l.cutr);
            }
            return in >= keep * n;
        };
        for (float way : {0.0f, 0.5f, 1.0f, 1.5708f}) {
            if (left(1, way)) continue;
            float lo = 0, hi = 1;
            for (int i = 0; i < 9; i++) (left(0.5f * (lo + hi), way) ? lo : hi) = 0.5f * (lo + hi);
            p.clipFrom = std::min(p.clipFrom, lo);
        }
    }
    const float further = beyond(u.mBokeh);
    p.onion = std::min(l.onion * s * mBokeh, 1.0f + 0.9f * further);
    // On a big disc a coloured edge as wide as on a small one is a smaller part of it.
    const float fringe = s * steep(std::min(u.mCa, 2.0f), 2) * (1 + 2 * beyond(u.mCa)) * std::min(1.0f, 54 * ps / std::max(p.maxCoc, 1.0f));
    p.rimc = clampv(0.5f * l.rimc * s * mBokeh, 0, 1.25f + further);
    p.arc = clampv(0.5f * l.arc * s * mBokeh, -1.25f - further, 1.25f + further);
    p.bubble = std::max(0.5f * l.bubble * s * mBokeh * ps, 0.0f);
    const float hole = l.hole * std::min(s * mBokeh, 1.0f), open = 1 - hole * hole;       // the part of the disc that lets light in
    // light across the blurred discs: traced through the design, or drawn from the traits
    for (int side = 0; side < 2; side++)
        for (int i = 0; i < DISC_RINGS; i++) {
            float* d = p.disc[side][i];
            const float q2 = (i + 0.5f) / DISC_RINGS, flip = side ? -1.0f : 1.0f;      // aberration flips across focus
            const float rim = clampv(0.5f * l.rim * s * mBokeh, -1, 1.25f + 0.75f * further) * flip;
            float profile = std::max(rim >= 0 ? 1 + rim * (4 * q2 * q2 * q2 * q2 - 0.8f) : 1 + rim * q2, 0.02f);
            if (l.disc[0] > 0) {                                           // or measured, of which a closed iris leaves the middle
                const float at = clampv(q2 * l.opening * l.opening * 8 - 0.5f, 0, 6.999f);
                const int k = int(at);
                profile = std::max(1 + (l.disc[k] + (l.disc[k + 1] - l.disc[k]) * (at - k) - 1) * s * mBokeh * flip, 0.02f);
            }
            const auto harder = [&](float v) { return further > 0 ? std::pow(v, 1 + 1.5f * further) : v; };
            profile = harder(profile);
            if (l.optics) {
                const Rgb& c = l.optics->disc[side][size_t(i)];
                const float mean = 0.25f * c.r + 0.5f * c.g + 0.25f * c.b;
                const float shape = l.drawn ? profile : harder(std::max(1 + (mean - 1) * s * mBokeh, 0.02f)), colour = fringe;
                d[0] = shape * std::max(1 + (c.r / mean - 1) * colour, 0.0f);
                d[1] = shape * std::max(1 + (c.g / mean - 1) * colour, 0.0f);
                d[2] = shape * std::max(1 + (c.b / mean - 1) * colour, 0.0f);
            } else {
                const float lc = std::min(l.loca * fringe, 0.9f) * (q2 - 0.5f) * flip;
                d[0] = d[2] = profile * (1 - lc);
                d[1] = profile * (1 + lc);
            }
            const float lit = clampv(i + 1 - DISC_RINGS * hole * hole, 0, 1) / open;
            for (int c = 0; hole > 0 && c < 3; c++) d[c] *= lit;
        }
    auto disc = [&](auto* t, int n) {
        for (int i = 0; i < n; i++) {
            float r = std::sqrt((i + 0.5f) / n), a = std::fmod(i * kGolden, 2 * kPi);
            t[i][0] = r * std::cos(a);
            t[i][1] = r * std::sin(a);
        }
    };
    disc(p.tap, p.taps);
    disc(p.few, FEW_TAPS);
    for (int i = 0; i < p.taps; i++) p.tap[i][2] = apertureEdge(l, std::fmod(i * kGolden, 2 * kPi));

    p.soft = l.soft * s * mSoft * ps;
    p.coma = l.coma * s * mSoft * ps;
    p.astig = l.astig * s * std::min(u.mSoft, 2.0f);
    p.ca = l.ca * s * mCa * 0.001f;

    // levels
    int mw = w, mh = h, off = 0, levels = 0;
    for (int i = 0; i < MAX_MIPS; i++) {
        mw = half(mw); mh = half(mh);
        p.mipW[i] = mw; p.mipH[i] = mh; p.mipOff[i] = off;
        off += mw * mh;
        levels = i + 1;
        if (std::min(mw, mh) <= 4) break;
    }
    mw = half(half(w)); mh = half(half(h)); off = 0;
    for (int i = 0; i < MAX_MIPS - 1; i++) {
        p.flW[i] = mw; p.flH[i] = mh; p.flOff[i] = off;
        off += mw * mh;
        if (std::min(mw, mh) <= 4) break;
        mw = half(mw); mh = half(mh);
    }

    // Scattered light: the lens's glow and any diffusion filters share one
    // pyramid, each with its own reach and colour.
    float scattered = 0;
    Rgb veil{0, 0, 0};
    auto scatter = [&](float amount, float size, float spread, Rgb colour) {
        if (amount <= 0) return;
        float centre = clampv(size, 0, 1) * 6.0f + std::log2(ps), w8[MAX_MIPS], sum = 0;
        for (int i = 0; i < levels; i++) {
            float d = (i - centre) / std::max(spread, 0.3f);
            w8[i] = std::exp(-d * d) + 1e-4f;
            sum += w8[i];
        }
        for (int i = 0; i < levels; i++) {
            p.glowW[i][0] += amount * colour.r * w8[i] / sum;
            p.glowW[i][1] += amount * colour.g * w8[i] / sum;
            p.glowW[i][2] += amount * colour.b * w8[i] / sum;
        }
        scattered += amount;
    };
    auto wash = [&](float amount, Rgb colour) {
        veil.r += amount * colour.r; veil.g += amount * colour.g; veil.b += amount * colour.b;
        p.veil += amount;
    };
    scatter(std::min(l.glow * s * mGlow, 0.85f + 0.12f * beyond(u.mGlow)), l.gsize, 1.3f, {1, 1, 1});
    wash(l.veil * s * mVeil, tinted(l.vcol, 1));

    p.contrast = l.contrast * s * mContrast;
    p.fR = p.fG = p.fB = p.grR = p.grG = p.grB = 1;
    if (rays) rays->clear();
    // Each filter can only scatter what the others let through, whatever their order.
    auto amountOf = [](const Filter& f, float k) { return std::min(f.amount * k, 0.8f); };
    auto hazeOf = [](const Filter& f, float k) { return std::min(f.wash * k, 1.0f); };
    float glass = 1, still = 1, flat = 1;                    // what they leave of a lamp, of the blacks, and of contrast
    float amounts = 0, hazes = 0;
    for (auto& slot : u.filters) {
        if (!slot.filter || slot.strength <= 0) continue;
        const float a = amountOf(*slot.filter, slot.strength), z = hazeOf(*slot.filter, slot.strength);
        amounts += a; glass *= 1 - a;
        hazes += z; still *= 1 - z;
        flat *= 1 + slot.filter->contrast * slot.strength;
    }
    const float share = amounts > 0 ? (1 - glass) / amounts : 0, hazeShare = hazes > 0 ? (1 - still) / hazes : 0;
    Rgb before{1, 1, 1};
    if (rays && lens.flares)
        for (auto& f : lens.flares->lines) {
            if (f.level * l.streak * s * mStreak <= 0) continue;
            rays->push_back({f.angle, 1.8f, kLine * f.level * l.streak * s * mStreak, f.light, leaning(f.light), true});
            rays->back().thick = f.thick;
            rays->back().even = true;
        }
    else if (rays && l.streak * s * mStreak > 0) rays->push_back({0, l.slen, l.streak * s * mStreak * 0.9f, tinted(l.scol, 1), leaning(tinted(l.scol, 1)), true});
    // light bent by the straight edges of a small iris: the star around lamps at f/11 and up
    if (rays && l.blades >= 3 && l.blades <= 9 && !lens.marks.empty() && s > 0) {
        const float n = lens.marks[0] / l.opening, small = clampv((2 * std::log2(n) - 5) / 4, 0, 1);
        const float gain = 0.9f * small * (1 - clampv(l.round, 0, 1)) * std::min(s, 1.0f) * mStreak;
        const int lines = l.blades % 2 ? l.blades : l.blades / 2;
        for (int i = 0; i < lines && gain > 0.005f; i++)
            rays->push_back({180.0f * i / lines + 20, 0.12f + 0.25f * small, gain * 4 / (lines + 2), {1, 1, 1}, {1, 1, 1}, true});
    }
    for (auto& slot : u.filters) {
        if (!slot.filter || slot.strength <= 0) continue;
        const Filter& f = *slot.filter;
        const float k = slot.strength, amount = amountOf(f, k);
        scatter(amount * share, f.size, f.spread, tinted(f.color, 1));
        wash(hazeOf(f, k) * hazeShare, {1, 1, 1});
        p.desat = 1 - (1 - p.desat) * (1 - std::min(f.desat * k, 1.0f));
        Rgb t = tinted(f.tint, f.kind == "color" ? std::sqrt(k) : k);      // so that 1/8 of a color still shows
        p.fR *= t.r; p.fG *= t.g; p.fB *= t.b;
        const Rgb dark{std::pow(f.grad.r, k), std::pow(f.grad.g, k), std::pow(f.grad.b, k)};
        p.grR *= dark.r; p.grG *= dark.g; p.grB *= dark.b;
        for (int i = 0; rays && i < f.lines; i++)            // its own scattering was part of how it was drawn
            rays->push_back({(f.lines == 1 ? 0 : u.starAngle) + 180.0f * i / f.lines, f.length * u.starLength,
                             f.gain * std::sqrt(k) / (1 - amount), tinted(f.scol, 1), tinted(f.scol, 1), false, before});
        before = {before.r * dark.r, before.g * dark.g, before.b * dark.b};
    }
    for (int i = 0; rays && i < int(rays->size()); i++) {
        Ray& r = (*rays)[size_t(i)];
        if (r.lens) continue;                                // what the lens draws is held back with its lamps
        r.gain *= glass;
        r.after = {p.grR / r.before.r, p.grG / r.before.g, p.grB / r.before.b};      // the first filter is the front one
    }
    p.contrast += flat - 1;
    p.lampGain = glass;
    if (const float cap = 0.9f + 0.08f * beyond(u.mGlow); scattered > cap) {
        for (auto& lv : p.glowW) for (float& c : lv) c *= cap / scattered;
        scattered = cap;
    }
    p.core = 1 - scattered;
    for (int c = 0; c < 3; c++) p.glowW[levels - 1][c] = std::max(p.glowW[levels - 1][c], 1e-4f);    // the veil divides by it
    if (p.veil > 0) { p.veilR = veil.r / p.veil; p.veilG = veil.g / p.veil; p.veilB = veil.b / p.veil; }
    p.veil = std::min(p.veil, 0.6f);
    auto direction = [](float deg, float& x, float& y) {     // 0 degrees points up
        x = std::sin(deg * kPi / 180); y = std::cos(deg * kPi / 180);
        if (std::fabs(x) < 1e-5f) x = 0;
        if (std::fabs(y) < 1e-5f) y = 0;
    };
    // Tilted as it looks on screen, whatever the shape of the frame, and from edge to edge
    // at every angle: the picture counts as 1 long in the direction of the fade.
    auto across = [&](float deg, float& x, float& y) {
        direction(deg, x, y);
        const float reach = std::fabs(x) * w + std::fabs(y) * h;
        x *= w / reach; y *= h / reach;
    };
    across(u.gradAngle, p.grX, p.grY);
    p.grPos = u.gradPos - 0.5f;
    p.grSoft = std::max(0.5f * u.gradSoft, 1e-3f);
    p.splitOn = u.diopter && hasDepth;
    across(u.diopterAngle + 90, p.spX, p.spY);            // 0 degrees = an upright seam
    p.spPos = u.diopterPos - 0.5f;
    p.spSoft = 0.03f;
    p.spFocus = u.diopterFocus;

    // flares
    const float th = clampv(u.flareThreshold, 0, 1);
    p.flareT = display ? 0.3f + 5.0f * th : 0.5f + 5.0f * th;
    static const float layout[8][3] = {   // position scale, radius, relative gain
        {-0.80f, 0.016f, 1.0f}, {-1.90f, 0.009f, 0.9f}, {-0.45f, 0.042f, 0.8f}, {2.10f, 0.012f, 0.7f},
        {-1.25f, 0.026f, 0.7f}, {-3.40f, 0.007f, 1.0f}, {0.55f, 0.055f, 0.6f}, {-0.60f, 0.022f, 0.7f}};
    unsigned hash = 2166136261u;
    for (char c : l.id) hash = (hash ^ unsigned(static_cast<unsigned char>(c))) * 16777619u;
    const float gg = l.ggain * s * mGhost;
    const bool traced = l.optics && !l.optics->ghosts.empty();
    p.ghostCount = gg > 0 ? std::min(traced ? int(l.optics->ghosts.size()) : std::min(l.ghosts, 8), u.draft ? 8 : MAX_GHOSTS) : 0;
    p.ghostTaps = u.draft ? 24 : u.best ? 128 : traced ? 44 : 32;
    p.rainbow = std::min(l.rainbow * s * mGhost, 1.5f);
    for (int i = 0; traced && i < p.ghostCount; i++) {
        // Real reflections of the sun are thousands of times weaker than the sun, but
        // footage clips it. So their brightness against each other comes from the
        // design, brought closer together, and the overall level from the lens's trait.
        const Optics::Ghost& g = l.optics->ghosts[size_t(i)];
        // seen from the lamp's side; the same light through a smaller hole, brought back
        // to the same exposure, makes a smaller ghost that is brighter against the picture
        const float radius = std::max(std::min(g.radius, g.iris * l.opening) * std::fabs(g.place), 0.002f);
        const float area = radius * radius / l.opening;          // held back like the levels below
        const float top = std::max({g.light.r, g.light.g, g.light.b, 1e-6f});
        // one so wide that it only greys the picture is part of the stray light, which is measured
        const float wide = 1 / (1 + std::pow(radius / 0.2f, 4.0f));
        const float level = 300 * gg * area * std::pow(top, 0.75f) / top * wide;
        p.ghost[i][0] = g.place;
        p.ghost[i][1] = radius;
        p.ghost[i][2] = level;
        p.ghost[i][3] = g.light.r; p.ghost[i][4] = g.light.g; p.ghost[i][5] = g.light.b;
        p.ghost[i][6] = g.corner.r; p.ghost[i][7] = g.corner.g; p.ghost[i][8] = g.corner.b;
    }
    if (lens.flares && gg > 0) {
        // the brightest first, so that a draft leaves out the faint ones
        const auto& spots = lens.flares->spots;
        p.ghostCount = std::min(int(spots.size()), u.draft ? 8 : MAX_GHOSTS);
        for (int i = 0; i < p.ghostCount; i++) {
            const Flares::Spot& f = spots[size_t(i)];
            const float level = kSpot * 2 * gg * f.level;
            const float put[12] = {f.across, f.rx, level, f.light.r, f.light.g, f.light.b, f.light.r, f.light.g, f.light.b, f.upright, f.ry, f.hollow};
            std::copy(put, put + 12, p.ghost[i]);
        }
    }
    for (int i = 0; !traced && !lens.flares && i < p.ghostCount; i++) {
        hash = hash * 1664525u + 1013904223u;
        float j = ((hash >> 16) & 255) / 255.0f - 0.5f;         // each lens gets its own spacing
        float hue = 0.35f * j;
        Rgb gc = tinted({l.gcol.r * (1 + hue), l.gcol.g, l.gcol.b * (1 - hue)}, 1);
        p.ghost[i][0] = layout[i][0] * (1 + 0.35f * j);
        p.ghost[i][1] = layout[i][1] * (1 + 0.5f * j) * std::max(l.opening, 0.1f);
        p.ghost[i][2] = 0.16f * gg * layout[i][2];
        p.ghost[i][3] = gc.r; p.ghost[i][4] = gc.g; p.ghost[i][5] = gc.b;
        const Rgb side = leaning(gc);
        p.ghost[i][6] = side.r; p.ghost[i][7] = side.g; p.ghost[i][8] = side.b;
    }
    p.haloGain = lens.flares ? 0 : l.halo * s * mGhost * 0.9f;
    p.haloRad = l.hrad;
    Rgb hc = tinted(l.hcol, 1);
    p.haloR = hc.r; p.haloG = hc.g; p.haloB = hc.b;
    if (u.flareHue != 0) {
        auto turn = [&](float& r, float& g, float& b) { const Rgb c = turned({r, g, b}, u.flareHue); r = c.r; g = c.g; b = c.b; };
        for (int i = 0; i < p.ghostCount; i++) for (int k = 3; k < 9; k += 3) turn(p.ghost[i][k], p.ghost[i][k + 1], p.ghost[i][k + 2]);
        turn(p.haloR, p.haloG, p.haloB);
    }
    for (Ray* r = rays ? rays->data() : nullptr; r && r != rays->data() + rays->size(); r++)
        if (r->lens) {
            r->length *= clampv(u.streakLength, 0, 2);
            r->colour = turned(r->colour, u.flareHue); r->corner = turned(r->corner, u.flareHue);
        }
    p.lightCount = u.flareMode == FLARES_AUTO ? 0 : std::min(std::max(u.lightCount, 0), std::min(kLights, MAX_LIGHTS));
    for (int i = 0; i < p.lightCount; i++) {
        const Light& a = u.lights[i];
        const float big = 0.2f * std::max(w, h) * clampv(a.size, 0.005f, 1), warm = clampv(a.warm, -1, 1);
        Rgb c{std::exp2(1.2f * warm), 1, std::exp2(-1.8f * warm)};
        const float level = std::max(a.gain, 0.0f) / (0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b);
        // a place in the reflections: they need a little to carry the lines
        const float put[8] = {a.x * w, a.y * h, a.kind == LIGHT_ALWAYS ? -big : big, c.r * level, c.g * level, c.b * level, std::max(a.streak, 0.0f), clampv(a.ghost, 0.001f, 4)};
        std::copy(put, put + 8, p.light[i]);
    }

    // geometry
    float d = s * u.mDist;
    if (u.mDist > 2) {
        const float now = l.k1 + l.k2;
        d = s * push(u.mDist, 1, most({l.k1, l.k2, 2 * l.bow}), now < 0 ? 0.13f : 0.8f, 2.2f);
        // no further than the picture can be bent before it folds over itself
        auto folds = [&](float by) {
            for (float r = 0.02f; r < 1.6f; r += 0.02f) {
                const float q = r * r;
                if (1 + 3 * l.k1 * by * q + 5 * l.k2 * by * q * q < 0.15f) return true;
                if (r * (1 + l.k1 * by * q + l.k2 * by * q * q) >= 1) return false;
            }
            return false;
        };
        while (d > 2 * s && folds(d)) d = std::max(0.95f * d, 2 * s);
    }
    p.k1 = l.k1 * d; p.k2 = l.k2 * d; p.ax = l.bow * d;
    bool bent = p.k1 != 0 || p.k2 != 0 || p.ax != 0;
    p.scale = bent ? fillScale(p.cx, p.cy, p.invR, w, h, p.k1, p.k2, p.ax) : 1.0f;
    p.scale *= 1.0f - std::min(l.breathe * s * mBreathe * clampv(u.focus, 0, 1), 0.5f);

    // The focus point is a place on screen, and the lens may have moved what is there.
    // The views of the depth map show it as it was.
    if (u.focusPick && u.view != VIEW_DEPTH && u.view != VIEW_MATTE) {
        const float x = (w * u.focusX - p.cx) * p.invR * p.scale, y = (h * u.focusY - p.cy) * p.invR * p.scale;
        const float q = x * x + y * y, m = 1 + p.k1 * q + p.k2 * q * q;
        p.focusX = clampv((p.cx + x * (m + p.ax * y * y) / p.invR) / w, 0, 1);
        p.focusY = clampv((p.cy + y * m / p.invR) / h, 0, 1);
        const float rx = (p.focusX - 0.5f) * w * p.invR * p.rmScale, ry = (p.focusY - 0.5f) * h * p.invR * p.rmScale;
        const float r = p.rmScale * (1 + p.rmK * (rx * rx + ry * ry));
        p.focusX = clampv(0.5f + (p.focusX - 0.5f) * r, 0, 1);
        p.focusY = clampv(0.5f + (p.focusY - 0.5f) * r, 0, 1);
    }

    p.vig = l.vig * s * mVig;
    p.vigP = std::max(l.vigp, 0.3f);
    Rgb c = tinted(glassColour(l, false), s * mTint), e = tinted(glassColour(l, true), s * mTint);
    p.cR = c.r; p.cG = c.g; p.cB = c.b;
    p.eR = e.r; p.eG = e.g; p.eB = e.b;
    p.skin = clampv(u.skin, 0, 1);
}

Workspace::~Workspace() {
    for (auto& s : slots_)
        if (s.buf) backend->release(s.buf);
}

Buf Workspace::get(int slot, size_t bytes) {
    if (slots_.size() <= size_t(slot)) slots_.resize(S_COUNT);
    Slot& s = slots_[slot];
    // shrink too, so one 8K clip does not hold on to memory for good
    if (s.bytes < bytes || s.bytes > bytes * 4) {
        if (s.buf) backend->release(s.buf);
        s = {};
        s.buf = backend->alloc(bytes);
        s.bytes = bytes;
    }
    return s.buf;
}

float lightFrom(const Settings& s) {
    const float th = clampv(s.flareThreshold, 0, 1);
    return s.transfer >= 1 && s.transfer <= 3 ? 0.35f + 0.5f * th : 0.125f * std::exp2(4 * th);
}

Found seekLight(const float* cells, int n, float largest, Lamp& lamp, const Lamp* like) {
    const float mid = 0.5f * float(n);
    std::vector<float> score(size_t(n) * n, 0.0f);
    std::vector<char> done(score.size(), 0);
    auto far = [&](float x, float y) { return std::hypot(x - mid, y - mid) / mid; };
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
        const float* c = cells + 4 * (size_t(y) * n + x);
        const float d = far(x + 0.5f, y + 0.5f);
        if (d < 1) score[size_t(y) * n + x] = c[2] * (1 - 0.8f * d);
    }
    Found best;
    float most = 0;
    std::vector<int> open;
    for (int round = 0; round < 48; round++) {
        size_t seed = 0;
        float top = 0;
        for (size_t i = 0; i < score.size(); i++) if (!done[i] && score[i] > top) { top = score[i]; seed = i; }
        if (top <= most) break;                             // nothing left can win: shape only takes away
        // all that hangs together and is at least half as bright
        const float edge = 0.5f * cells[4 * seed];
        double sum = 0, mx = 0, my = 0, xx = 0, yy = 0, xy = 0, cover = 0;
        bool cut = false;
        open.assign(1, int(seed));
        done[seed] = 1;
        while (!open.empty()) {
            const int i = open.back(), x = i % n, y = i / n;
            open.pop_back();
            const double v = std::max(double(cells[4 * size_t(i) + 1]), 1e-6), cx = x + 0.5, cy = y + 0.5;
            sum += v; mx += v * cx; my += v * cy; xx += v * cx * cx; yy += v * cy * cy; xy += v * cx * cy;
            cover += std::min(v / cells[4 * size_t(i)], 1.0);
            if (x == 0 || y == 0 || x == n - 1 || y == n - 1) { cut = true; continue; }
            for (int k : {i - 1, i + 1, i - n, i + n})
                if (!done[size_t(k)] && cells[4 * size_t(k)] >= edge) { done[size_t(k)] = 1; open.push_back(k); }
        }
        mx /= sum; my /= sum;
        // its two half widths, as of an ellipse; a cell has a width too
        const double a = xx / sum - mx * mx + 1 / 12.0, b = yy / sum - my * my + 1 / 12.0, c = xy / sum - mx * my;
        const double mean = (a + b) / 2, off = std::sqrt((a - b) * (a - b) / 4 + c * c);
        const float wide = 2 * float(std::sqrt(mean + off)), thin = 2 * float(std::sqrt(std::max(mean - off, 1 / 12.0)));
        const float d = far(float(mx), float(my));
        auto ramp = [](float lo, float hi, float v) { const float t = clampv((v - lo) / (hi - lo), 0, 1); return t * t * (3 - 2 * t); };
        // a lamp half behind something is no longer round, but strokes, edges and walls are longer still, or larger
        float sure = (1 - ramp(3.5f, 6, wide / thin)) * (1 - ramp(largest, 1.4f * largest, wide)) * ramp(0.4f, 0.6f, float(cover) / (3.1416f * wide * thin));
        if (cut) sure = 0;
        const Lamp now{std::max(std::sqrt(float(cover) / 3.1416f), 0.3f), cells[4 * seed], cells[4 * seed + 3]};
        if (like) {     // half covered it is smaller, and may be redder, but never much larger, dimmer or another color
            const float size = std::log2(now.radius / like->radius), light = std::log2(now.bright / like->bright), color = now.warm - like->warm;
            // above 4 the least grain makes a lamp jump, so there only the size of the jump counts a little
            const float dim = std::log2(std::min(now.bright, 4.0f) / std::min(like->bright, 4.0f));
            sure *= std::exp(-(size > 0 ? 1.5f : 0.2f) * size * size - 0.15f * light * light - (dim < 0 ? 0.6f : 0.0f) * dim * dim - 8 * color * color);
        }
        if (top * sure > most) {
            most = top * sure;
            best = {float(mx), float(my), sure * (1 - ramp(0.85f, 1, d))};
            lamp = now;
        }
    }
    return best;
}

void renderLens(Workspace& ws, const Lens& lens, const Settings& s, int w, int h,
                Image src, Image dst, const DepthMap* depth, Found* seen) {
    Backend& b = *ws.backend;
    if (isUntouched(s)) {
        b.begin(Params{});
        b.copyImage(dst.buf, dst.stride, src.buf, src.stride, w, h);
        b.end();
        return;
    }
    const int longest = std::max(w, h);
    if (s.draft && longest > 2048) {
        // Drafts of large frames are made at half size, or a quarter, and so on. Every
        // step down needs its own room: the graphics card may still be reading the last.
        int lw = w, lh = h;
        auto scale = [&](Image from, int fw, int fh, Image to, int tw, int th) {
            Pass q{};
            q.w = tw; q.h = th; q.inW = fw; q.inH = fh;
            q.inStride = from.stride; q.outStride = to.stride;
            const Buf bufs[4] = {from.buf, nullptr, nullptr, nullptr};
            b.begin(Params{});
            b.run(K_SCALE, bufs, to.buf, q);
            b.end();
        };
        Image in = src;
        for (int slot = S_LOWIN; std::max(lw, lh) > 2048 && slot <= S_LOWIN4; slot++) {
            const int fw = lw, fh = lh;
            lw = half(lw); lh = half(lh);
            const Image to{ws.get(slot, size_t(lw) * lh * kPixel), lw};
            scale(in, fw, fh, to, lw, lh);
            in = to;
        }
        const Image out{ws.get(S_LOWOUT, size_t(lw) * lh * kPixel), lw};
        renderLens(ws, lens, s, lw, lh, in, out, depth, seen);
        scale(out, lw, lh, dst, w, h);
        return;
    }
    Params p;
    std::vector<Ray> rays;
    buildParams(lens, s, w, h, depth != nullptr, p, &rays);
    const bool flaring = !rays.empty() || p.ghostCount > 0 || p.haloGain > 0;
    p.flaresOn = flaring;
    if (depth) { p.depthW = depth->w; p.depthH = depth->h; p.depthStride = depth->stride; }

    if (p.view == VIEW_DEPTH || p.view == VIEW_MATTE) {
        // only the map, so that dialling it in is quick; it comes in where the glow would be
        Pass q{};
        q.w = w; q.h = h;
        q.srcStride = src.stride; q.outStride = dst.stride;
        const Buf any = ws.get(S_FL, kPixel), in[4] = {any, depth ? depth->buf : any, any, src.buf};
        b.begin(p);
        b.run(K_FINAL, in, dst.buf, q);
        b.end();
        return;
    }

    int levels = 0, fl = 0;
    size_t mips = 0, flares = 0;
    while (levels < MAX_MIPS && p.mipW[levels] > 0) { mips += size_t(p.mipW[levels]) * p.mipH[levels]; levels++; }
    while (fl < MAX_MIPS && p.flW[fl] > 0) { flares += size_t(p.flW[fl]) * p.flH[fl]; fl++; }
    const size_t full = size_t(w) * h, quarter = size_t(p.flW[0]) * p.flH[0];

    Buf A = ws.get(S_A, full * kPixel), B = ws.get(S_B, full * kPixel);
    Buf M1 = ws.get(S_M1, mips * kPixel), M2 = ws.get(S_M2, mips * kPixel), G = ws.get(S_G, mips * kPixel);
    Buf F = ws.get(S_F, flares * kPixel), S0 = ws.get(S_S0, quarter * kPixel), S1 = ws.get(S_S1, quarter * kPixel);
    Buf FL = ws.get(S_FL, quarter * kPixel), SP = ws.get(S_SP, quarter * kPixel);
    Buf dim = flaring ? ws.get(S_DIM, quarter * kPixel) : nullptr;
    Buf Lit = flaring ? ws.get(S_LIT, flares * kPixel) : nullptr;
    Buf D = depth ? depth->buf : nullptr;

    auto pass = [&](int pw, int ph) {
        Pass q{};
        q.w = pw; q.h = ph;
        q.srcStride = src.stride;
        q.outStride = pw;
        return q;
    };
    auto run = [&](Kernel k, Buf i0, Buf i1, Buf i2, Buf i3, Buf out, const Pass& q) {
        Buf in[4] = {i0, i1, i2, i3};
        b.run(k, in, out, q);
    };
    auto pyramid = [&](Buf from, Buf to, bool forBlur) {
        for (int i = 0; i < levels; i++) {
            Pass q = pass(p.mipW[i], p.mipH[i]);
            q.outOff = p.mipOff[i];
            q.inW = i ? p.mipW[i - 1] : w;
            q.inH = i ? p.mipH[i - 1] : h;
            q.inOff = i ? p.mipOff[i - 1] : 0;
            q.inStride = q.inW;
            q.step = forBlur;
            run(K_DOWN, i ? to : from, nullptr, nullptr, nullptr, to, q);
        }
    };

    // all but small frames get their large blurs at half size
    const bool blurring = p.maxCoc > 0.5f || std::fabs(p.fieldCurve) > 0.5f, halves = !s.best && (longest >= 1280 || s.draft);
    Buf low = blurring && halves ? ws.get(S_HALF, size_t(p.mipW[0]) * p.mipH[0] * kPixel) : nullptr;
    const bool bends = p.soft + std::fabs(p.coma) > 0.35f, spreads = p.core < 1 || p.veil > 0;

    Buf look = nullptr;
    if (blurring) {
        const Lens iris = closeIris(lens, s.closed);
        std::vector<float> spiral(4 * SPIRAL);
        for (int i = 0; i < p.taps * p.turns; i++) {
            const float r = std::sqrt(i + 0.5f), a = std::fmod(i * kGolden, 2 * kPi);
            float* t = &spiral[4 * size_t(i)];
            t[0] = r * std::cos(a); t[1] = r * std::sin(a); t[2] = r; t[3] = apertureEdge(iris, a);
        }
        look = ws.get(S_LOOK, (4 * SPIRAL + full + mips) * sizeof(float));
        b.upload(look, spiral.data(), spiral.size() * sizeof(float));
    }

    b.begin(p);
    Pass whole = pass(w, h);
    run(K_PREP, src.buf, D, nullptr, nullptr, A, whole);

    Buf cur = A, other = B;
    Buf sources = M2;                  // flares come from the lamps, not from their blurred discs
    if (blurring) {
        pyramid(A, M1, true);
        run(K_COC, A, nullptr, nullptr, nullptr, look, whole);
        for (int i = 0; p.turns > 1 && i < levels; i++) {
            Pass q = pass(p.mipW[i], p.mipH[i]);
            q.step = i;
            run(K_PEAK, M1, look, nullptr, nullptr, look, q);
        }
        if (low) {
            Pass q = pass(p.mipW[0], p.mipH[0]);
            q.step = 1;
            run(K_BOKEH, A, M1, nullptr, look, low, q);
            q = whole;
            q.inW = p.mipW[0]; q.inH = p.mipH[0];
            run(K_MERGE, A, M1, low, look, B, q);
        } else {
            run(K_BOKEH, A, M1, nullptr, look, B, whole);
        }
        std::swap(cur, other);
        if (spreads || bends) pyramid(cur, M2, false);
        sources = M1;
    } else if (flaring || spreads || bends) {
        pyramid(cur, M2, false);
    }

    const float th = clampv(s.flareThreshold, 0, 1);
    const bool display = s.transfer >= 1 && s.transfer <= 3;
    const float lit = lightFrom(s);
    // a lens needs a real lamp: close to clipping, or well above white where the footage goes that far
    const float bare = display ? 1 - 0.4f * std::exp2(-3.5f * th) : 0.5f * std::exp2(4.4f * th);
    auto shrinkAll = [&](Buf to, int count) {
        for (int i = 1; i < count; i++) {
            Pass q = pass(p.flW[i], p.flH[i]);
            q.outOff = p.flOff[i];
            q.inW = p.flW[i - 1]; q.inH = p.flH[i - 1];
            q.inOff = p.flOff[i - 1]; q.inStride = q.inW;
            q.b = 1;                             // w is an amount of light too
            run(K_DOWN, to, nullptr, nullptr, nullptr, to, q);
        }
    };
    // the lamps alone, at quarter size and below
    auto lamps = [&](Buf from, Buf to, float above, float most, float soft, float eager, float bright, float around, float wall, int count) {
        Pass q = pass(p.flW[0], p.flH[0]);
        q.a = above; q.b = most;
        q.r = soft; q.g = eager; q.bl = bright; q.dx = wall; q.dy = wall < 0.8f ? 1.0f : 0.85f;
        // what is around a lamp: cells of about 32 pixels in a picture 1920 long, if around is 4
        const float level = clampv(around + std::log2(longest / 1920.0f), 0, float(levels - 1));
        q.inW = int(std::lround(level));
        if (wall < 0.8f) {                       // the same at every size: between two levels, in 1/1000
            q.inW = int(level);
            q.inH = q.inW + 1 < levels ? int((level - float(q.inW)) * 1000) : 0;
        }
        q.step = wall >= 0.8f;                   // look for real lamps
        run(K_BRIGHT, from, nullptr, nullptr, nullptr, to, q);
        shrinkAll(to, count);
    };
    if (flaring) {
        const bool placed = s.flareMode != FLARES_AUTO, found = s.flareMode != FLARES_MANUAL;
        if (found) lamps(sources, F, p.flareT, display ? 3.0f : 1.5f, bare, 1, 1, 4, 0.8f, fl);
        // A star or streak filter works on every light there is, also on the dull ones
        // of flat and log footage, which are far below white.
        Buf Star = nullptr;
        for (const Ray& r : rays) if (!r.lens) Star = ws.get(S_STAR, flares * kPixel);
        if (Star) lamps(sources, Star, p.flareT, 8.0f, display ? 0.05f + 0.7f * th : 0.7f * lit, 2.4f - 1.4f * th, 2.3f, 6, 0.64f, 1);
        if (found) {
            // a lens flares for the few lamps that outshine the rest, not for every one in a crowd
            Pass q = pass(p.flW[0], p.flH[0]);
            int cell = 0;
            while (cell < fl - 1 && std::max(p.flW[cell], p.flH[cell]) > 40) cell++;
            q.inW = fl - 1;
            Pass sum = pass(1, 1);
            sum.step = -1;
            sum.inW = fl - 1;
            run(K_CROWD, F, nullptr, nullptr, nullptr, S0, sum);
            q.step = cell;
            q.a = p.lampGain;
            run(K_CROWD, F, S0, nullptr, nullptr, Lit, q);
        }
        for (int i = 0; seen && i < kLights; i++) seen[i] = {s.lights[i].x, s.lights[i].y, i < p.lightCount ? 1.0f : 0.0f};
        std::vector<Pass> seek;
        std::vector<int> who;
        constexpr int side = 160;
        for (int i = 0; placed && i < p.lightCount; i++) {
            const float reach = s.lights[i].reach * longest;
            if (s.lights[i].kind != LIGHT_PICTURE || reach < 4) continue;
            Pass q = pass(side, side);
            q.a = std::max(2 * reach / side, 1.0f);
            q.dx = p.light[i][0] - 0.5f * side * q.a; q.dy = p.light[i][1] - 0.5f * side * q.a;
            q.r = lit;
            // the samples are a quarter of a cell apart, level 0 is at half size
            q.inW = std::min(std::max(int(std::lround(std::log2(q.a / 8))), 0), levels - 1);
            q.outOff = int(seek.size()) * side * side; q.outStride = side;
            seek.push_back(q); who.push_back(i);
        }
        if (!seek.empty()) {
            const size_t bytes = seek.size() * side * side * kPixel;
            Buf spots = ws.get(S_SEEK, kLights * size_t(side) * side * kPixel);
            for (auto& q : seek) run(K_SEEK, sources, nullptr, nullptr, nullptr, spots, q);
            b.end();
            std::vector<float> cells(bytes / sizeof(float));
            b.download(cells.data(), spots, bytes);
            for (size_t k = 0; k < seek.size(); k++) {
                const Pass& q = seek[k];
                Lamp lamp;
                const Found f = seekLight(&cells[k * side * side * 4], side, 0.06f * longest / q.a, lamp);
                float* light = p.light[who[k]];
                if (f.sure > 0) {
                    light[0] = q.dx + f.x * q.a; light[1] = q.dy + f.y * q.a;
                    light[2] = std::max(light[2], 1.3f * lamp.radius * q.a);
                }
                for (int c = 3; c < 6; c++) light[c] *= f.sure;
                if (seen) seen[who[k]] = {light[0] / w, light[1] / h, f.sure};
            }
            b.begin(p);
        }
        if (placed) {
            Pass q = pass(p.flW[0], p.flH[0]);
            q.a = p.lampGain; q.r = lit;
            q.b = 0.5f; q.g = lens.flares ? 0.3f : 1;                    // as strong as a clipped lamp that is found
            q.step = found ? lens.flares ? 1 : 2 : 0;
            run(K_PLACE, sources, Lit, nullptr, nullptr, Lit, q);
        }
        shrinkAll(Lit, fl);
        // lines, each added to the ones before
        Buf acc = FL, spare = SP;
        int drawn = 0;
        for (const Ray& r : rays) {
            Pass q = pass(p.flW[0], p.flH[0]);
            float a = r.angle * kPi / 180;
            q.dx = std::cos(a); q.dy = std::sin(a);
            if (std::fabs(q.dy) < 1e-5f) q.dy = 0;
            if (std::fabs(q.dx) < 1e-5f) q.dx = 0;
            q.a = 1.0f; q.b = r.even ? 0 : 0.12f;
            q.step = std::max(1, int(0.13f * clampv(r.length, 0, r.lens ? 4.0f : 2.0f) * std::max(p.flW[0], p.flH[0])));
            auto through = [&](Buf light, const Rgb& g, Buf to) {      // a graduated filter in the way
                if (r.lens || (g.r == 1 && g.g == 1 && g.b == 1)) return light;
                Pass d = pass(p.flW[0], p.flH[0]);
                d.step = -2;
                d.r = g.r; d.g = g.g; d.bl = g.b;
                run(K_CROWD, light, nullptr, nullptr, nullptr, to, d);
                return to;
            };
            const bool core = r.even || (r.lens && placed);          // w says how much of a lamp the lines get
            Buf lamp = through(r.lens ? Lit : Star, r.before, dim);
            const float soft = r.even ? clampv(std::log2(std::max(r.thick * longest / 1920.0f / 8, 1.0f)), 0, std::max(float(fl) - 1.01f, 0.0f)) : 0;
            if (core) {
                q.r = 1 + soft;
                run(K_STREAK, Lit, Lit, nullptr, nullptr, dim, q);
                q.r = 0;
                lamp = dim;
            }
            Buf from = lamp, to = S0;
            while (true) {
                q.g = !r.lens && q.step == 1 ? 6.0f : 0;
                run(K_STREAK, from, lamp, nullptr, nullptr, to, q);
                from = to;
                to = to == S0 ? S1 : S0;
                if (q.step == 1) break;
                q.step = std::max(1, q.step / 3);
            }
            from = through(from, r.after, to);
            Pass t = pass(p.flW[0], p.flH[0]);
            t.a = r.lens ? r.gain : 1.6f * r.gain; t.r = r.colour.r; t.g = r.colour.g; t.bl = r.colour.b;
            t.b = r.corner.r; t.dx = r.corner.g; t.dy = r.corner.b;
            t.step = drawn++ > 0;
            run(K_TINT, from, acc, nullptr, nullptr, spare, t);
            std::swap(acc, spare);
        }
        Pass q = pass(p.flW[0], p.flH[0]);
        q.step = drawn > 0;
        if (longest >= 2560 && fl > 1) {
            // reflections are soft: large frames get them as fine as an HD one does
            Pass coarse = pass(p.flW[1], p.flH[1]);
            run(K_GHOST, Lit, acc, nullptr, nullptr, S1, coarse);
            q.step = drawn > 0 ? 2 : 3;
            q.inW = coarse.w; q.inH = coarse.h;
            run(K_GHOST, S1, acc, nullptr, nullptr, spare, q);
        } else run(K_GHOST, Lit, acc, nullptr, nullptr, spare, q);
        FL = spare;
    }
    if (spreads)
        for (int i = levels - 1; i >= 0; i--) {
            Pass q = pass(p.mipW[i], p.mipH[i]);
            q.step = i;
            run(K_UP, M2, G, nullptr, nullptr, G, q);
        }
    if (bends) {
        run(K_ABERR, cur, M2, nullptr, nullptr, other, whole);
        std::swap(cur, other);
    }
    Pass last = whole;
    last.outStride = dst.stride;
    run(K_FINAL, cur, G, FL, src.buf, dst.buf, last);
    b.end();
}

void shrinkForDepth(Workspace& ws, const Settings& s, int w, int h, Image src,
                    int outW, int outH, float gain, std::vector<float>& rgba) {
    Params p{};
    p.w = w; p.h = h;
    p.transfer = s.transfer;
    size_t bytes = size_t(outW) * outH * kPixel;
    Buf t = ws.get(S_SHRINK, bytes);
    Pass q{};
    q.w = outW; q.h = outH; q.inW = w; q.inH = h;
    q.srcStride = src.stride;
    q.a = gain;
    Buf in[4] = {src.buf, nullptr, nullptr, nullptr};
    ws.backend->begin(p);
    ws.backend->run(K_SHRINK, in, t, q);
    ws.backend->end();
    rgba.resize(size_t(outW) * outH * 4);
    ws.backend->download(rgba.data(), t, bytes);
}
